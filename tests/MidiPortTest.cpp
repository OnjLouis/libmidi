#include "pch.h"
#include "Exception.h"
#include "IFF.h"
#include "MIDIProcessor.h"
#include <set>

namespace midi
{
// Call the private SMF parser without changing its access or MSVC symbol name.
struct processor_test_access
{
    static bool Parse(const std::vector<uint8_t> & file, container_t & container)
    {
        return processor_t::ProcessSMF(file, container);
    }
};
}

namespace
{
using bytes_t = std::vector<uint8_t>;
void Require(bool condition, const char * message)
{
    if (!condition) throw std::runtime_error(message);
}
bytes_t MakeSMF(const std::vector<bytes_t> & tracks)
{
    bytes_t file = {'M','T','h','d',0,0,0,6,0,1,0,static_cast<uint8_t>(tracks.size()),1,0xE0};
    for (const auto & track : tracks)
    {
        file.insert(file.end(), {'M','T','r','k'});
        const auto size = static_cast<uint32_t>(track.size());
        for (int shift = 24; shift >= 0; shift -= 8) file.push_back(static_cast<uint8_t>(size >> shift));
        file.insert(file.end(), track.begin(), track.end());
    }
    return file;
}
std::vector<midi::message_t> Parse(const bytes_t & file, midi::container_t & container,
    midi::sysex_table_t & table, std::vector<uint8_t> & ports)
{
    Require(midi::processor_test_access::Parse(file, container), "SMF parsing failed");
    std::vector<midi::message_t> stream;
    uint32_t begin, end;
    container.SerializeAsStream(0, stream, table, ports, begin, end, 0);
    return stream;
}
void TestInstrumentLabels()
{
    // FF 04 describes a sound, even on a setup-only track. It is not a device port.
    auto file = MakeSMF({{0,0xff,4,1,'S',0,0xf0,8,0x43,0x10,0x4c,8,8,7,4,0xf7,1,0xff,0x2f,0},
                         {0,0xff,4,1,'A',0,0x90,60,100,1,0xff,0x2f,0},
                         {0,0xff,4,1,'B',0,0x98,36,100,1,0xff,0x2f,0}});
    midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
    const auto stream = Parse(file, container, table, ports);
    Require(ports.size() == 1 && ports.front() == 0, "Instrument label created a phantom port");
    const uint8_t* data; size_t size; uint8_t port;
    Require(stream.size() == 3 && stream[0].IsSysEx() &&
        table.GetItem(stream[0].Data & 0x7fffffff, data, size, port) && port == 0 &&
        stream[1].Data >> 24 == port && stream[2].Data >> 24 == port, "Setup and notes separated");
}
void TestPorts(bool yamaha)
{
    std::vector<bytes_t> tracks;
    for (uint8_t port = 0; port < 4; ++port)
    {
        bytes_t track = yamaha ? bytes_t{0,0xFF,0x7F,4,0x43,0,1,port} : bytes_t{0,0xFF,0x21,1,port};
        track.insert(track.end(), {0,0xFF,4,1,static_cast<uint8_t>('A' + port)});
        for (uint8_t channel = 0; channel < 16; ++channel)
            track.insert(track.end(), {0,static_cast<uint8_t>(0x90|channel),60,100});
        track.insert(track.end(), {1,0xFF,0x2F,0});
        tracks.push_back(track);
    }
    midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
    const auto stream = Parse(MakeSMF(tracks), container, table, ports);
    std::set<uint32_t> pairs;
    for (const auto & event : stream)
        if ((event.Data & 0xF0) == 0x90) pairs.insert(event.Data & 0x7F00000F);
    Require(pairs.size() == 64, "64 independent port/channel pairs were not preserved");
    Require(container.GetChannelCount(0) == 64, "Channel-count metadata folds the fourth port");
    Require(ports == std::vector<uint8_t>({0,1,2,3}), "Port list is incorrect");
    bytes_t roundtrip; container.SerializeAsSMF(roundtrip);
    Require(roundtrip == MakeSMF(tracks), "Port metadata did not round-trip unchanged");
}
void TestChangesAndSysEx()
{
    const bytes_t track = {0,0xFF,0x7F,4,0x43,0,1,0, 0,0x90,60,100,
        1,0xFF,0x7F,4,0x43,0,1,3, 0,0xB0,7,80, 0,0xE0,0,65,
        0,0xF0,5,0x7E,0x7F,9,1,0xF7, 0,0x90,64,100, 1,0xFF,0x2F,0};
    midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
    const auto stream = Parse(MakeSMF({track}), container, table, ports);
    Require(ports == std::vector<uint8_t>({0,3}), "Mid-track Yamaha port change was lost");
    Require((stream[0].Data >> 24) == 0, "Earlier event moved to later port");
    for (size_t i : {size_t(1),size_t(2),size_t(4)})
        Require((stream[i].Data >> 24) == 1, "Controller, bend or note reached the wrong normalized port");
    const uint8_t * data; size_t size; uint8_t port;
    Require(table.GetItem(stream[3].Data & 0x7FFFFFFF, data, size, port) && port == 1,
        "SysEx reached the wrong port");
}
void TestUnrelatedMetadata()
{
    for (const bytes_t & marker : {bytes_t{0x43,0,2,3}, bytes_t{0x41,0,1,3},
        bytes_t{0x43,0,1}, bytes_t{0x43,0,1,3,0}, bytes_t{0x43,0,1,0x80}})
    {
        bytes_t track = {0,0xFF,0x7F,static_cast<uint8_t>(marker.size())};
        track.insert(track.end(), marker.begin(), marker.end());
        track.insert(track.end(), {0,0x90,60,100,1,0xFF,0x2F,0});
        midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
        Parse(MakeSMF({track}), container, table, ports);
        Require(ports == std::vector<uint8_t>({0}), "Unrelated or malformed metadata changed the port");
    }
}
void TestRolandLayout(int variant = 0)
{
    std::vector<bytes_t> tracks{{0,0xF0,10,0x41,0x10,0x42,0x12,0,0,0x7F,0,1,0xF7,0,0xFF,0x2F,0}};
    if (variant == 4) tracks[0] = {0,0xFF,0x2F,0};
    for (unsigned part = 0; part < 32; ++part)
    {
        std::string name = "Part" + std::string(1, part < 16 ? 'A' : 'B') + " " + std::to_string(part % 16 + 1) + "ch.";
        if (variant == 1 && part == 31) name = "Unrelated track";
        bytes_t track;
        if (variant == 2 && part == 20) track.insert(track.end(), {0,0xFF,0x21,1,0});
        track.insert(track.end(), {0,0xFF,3,static_cast<uint8_t>(name.size())});
        track.insert(track.end(), name.begin(), name.end());
        if (variant == 5 && part == 20) track.insert(track.end(), {0,0xFF,9,1,'A'});
        const auto channel = static_cast<uint8_t>(variant == 3 && part == 31 ? 0 : part % 16);
        track.insert(track.end(), {0,static_cast<uint8_t>(0xC0|channel),30,
            0,static_cast<uint8_t>(0xB0|channel),7,90,0,static_cast<uint8_t>(0xE0|channel),0,65,
            0,static_cast<uint8_t>(0x90|channel),60,100,1,60,0,0,0xFF,0x2F,0});
        tracks.push_back(track);
    }
    const auto file = MakeSMF(tracks);
    midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
    const auto stream = Parse(file, container, table, ports);
    const unsigned expected = variant == 0 ? 2 : 1;
    for (size_t i = 0; i < container.GetTracks().size(); ++i)
        Require(container.GetTracks()[i].GetInitialPort() == (variant == 0 && i > 16 ? 1 : 0),
            "Roland inference overrode explicit or ambiguous routing");
    if (variant != 5)
    {
        Require(ports.size() == expected, "Roland labelled layout routing/explicit priority is incorrect");
        Require(container.GetChannelCount(0) == expected * 16, "Roland channel metadata is incorrect");
    }
    if (variant == 0)
    {
        for (size_t i = 1; i < stream.size(); ++i)
            Require((stream[i].Data >> 24) == (i <= 128 ? (i - 1) / 64 : (i - 129) / 16),
                "Roland setup/note messages changed port incorrectly");
    }
    bytes_t roundtrip; container.SerializeAsSMF(roundtrip);
    Require(roundtrip == file, "Inferred ports were written into the original MIDI");
}
void TestRolandPrefixLayout(int variant)
{
    std::vector<bytes_t> tracks{{0,0xF0,10,0x41,0x10,0x42,0x12,0x40,0,0x7F,0,0x41,0xF7,0,0xFF,0x2F,0}};
    if (variant == 1) tracks[0] = {0,0xFF,0x2F,0};
    if (variant == 6) tracks[0][11] = 0x42;
    if (variant == 7) tracks[0].insert(tracks[0].begin(), {0,0xFF,9,1,'A'});
    for (unsigned part : {0U, 1U, 9U, 16U, 18U, 25U})
    {
        const auto channel = static_cast<uint8_t>(part % 16);
        std::string name = std::string(1, part < 16 ? 'A' : 'B') +
            (channel < 9 ? "0" : "") + std::to_string(channel + 1) + "-Instrument";
        if (variant == 2 && part == 18) name = "B04-Instrument";
        if (variant == 3 && part == 18) name = "B01-Instrument";
        if (variant == 4 && part >= 16) name[0] = 'A';
        bytes_t track;
        if (variant == 5 && part == 18) track.insert(track.end(), {0,0xFF,0x21,1,0});
        track.insert(track.end(), {0,0xFF,3,static_cast<uint8_t>(name.size())});
        track.insert(track.end(), name.begin(), name.end());
        track.insert(track.end(), {0,static_cast<uint8_t>(0xC0|channel),30,
            0,static_cast<uint8_t>(0x90|channel),60,100,1,60,0,0,0xFF,0x2F,0});
        if (variant == 8 && part == 18)
            track.insert(track.end() - 4, {0,0x93,62,100});
        tracks.push_back(track);
    }
    const auto file = MakeSMF(tracks);
    midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
    const auto stream = Parse(file, container, table, ports);
    for (size_t i = 1; i < tracks.size(); ++i)
        Require(container.GetTracks()[i].GetInitialPort() == (variant == 0 && i > 3 ? 1 : 0),
            "Roland A01/B01 prefix routing or rejection is incorrect");
    Require(ports.size() == (variant == 0 ? 2 : 1), "Roland prefix port list wrong");
    bytes_t roundtrip; container.SerializeAsSMF(roundtrip);
    Require(roundtrip == file, "Prefix inference changed the SMF");
    midi::track_t copy(container.GetTracks()[4]);
    midi::track_t assigned; assigned = copy;
    Require(assigned.GetInitialPort() == (variant == 0 ? 1 : 0), "Copied prefix routing was lost");
}
}

int main(int argc, char ** argv)
{
    try
    {
        if (argc > 1)
        {
            for (int i = 1; i < argc; ++i)
            {
                std::ifstream file(argv[i], std::ios::binary);
                Require(file.good(), "Could not open supplied MIDI file");
                const bytes_t bytes((std::istreambuf_iterator<char>(file)), {});
                midi::container_t container; midi::sysex_table_t table; std::vector<uint8_t> ports;
                const auto stream = Parse(bytes, container, table, ports);
                std::cout << argv[i] << ": tracks=" << container.GetTrackCount()
                    << " channels=" << container.GetChannelCount(0) << " ports=" << ports.size()
                    << " events=" << stream.size() << '\n';
                std::cout << "  port map:";
                for (uint8_t port : ports) std::cout << ' ' << static_cast<unsigned>(port);
                std::cout << '\n';
            }
            return 0;
        }
        TestInstrumentLabels(); TestPorts(true); TestPorts(false); TestChangesAndSysEx(); TestUnrelatedMetadata();
        for (int variant = 0; variant < 6; ++variant) TestRolandLayout(variant);
        for (int variant = 0; variant < 9; ++variant) TestRolandPrefixLayout(variant);
        std::cout << "MIDI port regression tests passed\n";
        return 0;
    }
    catch (const std::exception & error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
