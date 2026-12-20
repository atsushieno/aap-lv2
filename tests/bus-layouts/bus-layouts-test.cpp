#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <aap/android-audio-plugin.h>
#include <aap/ext/buses.h>
#include <aap/ext/plugin-info.h>

extern "C" AndroidAudioPluginFactory* GetAndroidAudioPluginFactoryLV2Bridge();

namespace {
constexpr int32_t FRAMES = 64, MIDI_SIZE = 4096;

struct Case {
    std::string name;
    bool grouped;
    std::vector<std::string> designations;
    std::string tag;
    std::vector<int32_t> channel_ports;
};

const std::vector<Case> cases{
    {"MonoGroup", true, {"center"}, "mono", {0}},
    {"StereoGroup", true, {"left", "right"}, "stereo", {0, 1}},
    {"right port first", true, {"right", "left"}, "stereo", {1, 0}},
    {"MidSideGroup", true, {"center", "side"}, "discrete(2)", {0, 1}},
    {"left, center, right", true, {"left", "center", "right"}, "lcr", {0, 2, 1}},
    {"ThreePointZeroGroup", true, {"left", "right", "rearCenter"}, "discrete(3)", {0, 1, 2}},
    {"FourPointZeroGroup", true, {"left", "center", "right", "rearCenter"}, "discrete(4)", {0, 1, 2, 3}},
    {"rear quad", true, {"left", "right", "rearLeft", "rearRight"}, "quad", {0, 1, 2, 3}},
    {"side quad", true, {"sideLeft", "sideRight", "left", "right"}, "quad", {2, 3, 0, 1}},
    {"FivePointOneGroup", true, {"left", "center", "right", "rearLeft", "rearRight", "lowFrequencyEffects"},
        "5.1", {0, 2, 1, 5, 3, 4}},
    {"side 5.1", true, {"left", "center", "right", "sideLeft", "sideRight", "lowFrequencyEffects"},
        "5.1", {0, 2, 1, 5, 3, 4}},
    {"SixPointOneGroup", true, {"left", "center", "right", "sideLeft", "sideRight", "rearCenter", "lowFrequencyEffects"},
        "discrete(7)", {0, 1, 2, 3, 4, 5, 6}},
    {"SevenPointOneGroup", true,
        {"left", "center", "right", "sideLeft", "sideRight", "rearLeft", "rearRight", "lowFrequencyEffects"},
        "7.1", {0, 2, 1, 7, 5, 6, 3, 4}},
    {"SevenPointOneWideGroup", true,
        {"left", "centerLeft", "center", "centerRight", "right", "rearLeft", "rearRight", "lowFrequencyEffects"},
        "discrete(8)", {0, 1, 2, 3, 4, 5, 6, 7}},
    {"AmbisonicBH1P1Group", true, {"ACN0", "ACN1", "ACN2", "ACN3"}, "discrete(4)", {0, 1, 2, 3}},
    {"ungrouped, right port first", false, {"right", "left"}, "stereo", {1, 0}},
    {"no designations", true, {"", ""}, "", {0, 1}},
    {"one designation missing", true, {"right", ""}, "", {0, 1}},
    {"duplicate designations", true, {"left", "left"}, "discrete(2)", {0, 1}},
};

void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::string pluginUri(size_t index) { return "urn:aap-test:bus-layouts-" + std::to_string(index); }

void writeBundle(const std::string& bundle) {
    const std::string prefixes = "@prefix doap: <http://usefulinc.com/ns/doap#> .\n"
        "@prefix lv2: <http://lv2plug.in/ns/lv2core#> .\n"
        "@prefix pg: <http://lv2plug.in/ns/ext/port-groups#> .\n"
        "@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n";
    std::ofstream manifest{bundle + "/manifest.ttl"}, plugins{bundle + "/plugins.ttl"};
    manifest << prefixes;
    plugins << prefixes;
    for (size_t i = 0; i < cases.size(); i++) {
        auto& test = cases[i];
        auto uri = pluginUri(i);
        manifest << "<" << uri << "> a lv2:Plugin ; lv2:binary <bus-layouts-probe.dylib> ; rdfs:seeAlso <plugins.ttl> .\n";
        plugins << "<" << uri << "-in> a pg:InputGroup ; lv2:symbol \"in\" .\n"
                << "<" << uri << "-out> a pg:OutputGroup ; lv2:symbol \"out\" .\n"
                << "<" << uri << "> a lv2:Plugin ; doap:name \"Probe\" ; doap:license <urn:aap-test:none> ";
        if (test.grouped)
            plugins << "; pg:mainInput <" << uri << "-in> ; pg:mainOutput <" << uri << "-out> ";
        auto channels = test.designations.size();
        for (size_t port = 0; port < channels * 2; port++) {
            bool isInput = port < channels;
            auto& designation = test.designations[port % channels];
            plugins << "; lv2:port [ a lv2:AudioPort , lv2:" << (isInput ? "InputPort" : "OutputPort")
                    << " ; lv2:index " << port << " ; lv2:symbol \"p" << port << "\" ; lv2:name \"P" << port << "\" ";
            if (test.grouped)
                plugins << "; pg:group <" << uri << (isInput ? "-in> " : "-out> ");
            if (!designation.empty())
                plugins << "; lv2:designation pg:" << designation << " ";
            plugins << "] ";
        }
        plugins << ".\n";
    }
}

int32_t channelCount;
std::vector<std::vector<float>> audio;
std::vector<uint8_t> midiIn(MIDI_SIZE), midiOut(MIDI_SIZE);

aap_plugin_info_t getPluginInfo(aap_host_plugin_info_extension_t*, AndroidAudioPluginHost*, const char*) {
    aap_plugin_info_t info{};
    info.get_port_count = [](aap_plugin_info_t*) -> uint32_t { return channelCount * 2 + 2; };
    info.get_port = [](aap_plugin_info_t*, uint32_t index) {
        aap_plugin_info_port_t port{};
        port.context = (void*) (intptr_t) index;
        port.content_type = [](aap_plugin_info_port_t* p) {
            return (intptr_t) p->context < channelCount * 2 ? AAP_CONTENT_TYPE_AUDIO : AAP_CONTENT_TYPE_MIDI2;
        };
        port.direction = [](aap_plugin_info_port_t* p) {
            auto i = (intptr_t) p->context;
            return i < channelCount || i == channelCount * 2 ? AAP_PORT_DIRECTION_INPUT : AAP_PORT_DIRECTION_OUTPUT;
        };
        return port;
    };
    return info;
}
aap_host_plugin_info_extension_t pluginInfoExtension{getPluginInfo};
AndroidAudioPluginHost host{nullptr, [](AndroidAudioPluginHost*, const char* uri) -> void* {
    return !strcmp(uri, AAP_PLUGIN_INFO_EXTENSION_URI) ? &pluginInfoExtension : nullptr;
}, [](AndroidAudioPluginHost*) {}};

aap_buffer_t makeBuffer() {
    aap_buffer_t buffer{};
    buffer.num_frames = [](aap_buffer_t*) -> int32_t { return FRAMES; };
    buffer.num_ports = [](aap_buffer_t*) -> int32_t { return channelCount * 2 + 2; };
    buffer.get_buffer = [](aap_buffer_t*, int32_t index) -> void* {
        return index < channelCount * 2 ? (void*) audio[index].data() :
               index == channelCount * 2 ? (void*) midiIn.data() : (void*) midiOut.data();
    };
    buffer.get_buffer_size = [](aap_buffer_t*, int32_t index) -> int32_t {
        return index < channelCount * 2 ? FRAMES * (int32_t) sizeof(float) : MIDI_SIZE;
    };
    return buffer;
}

void run(AndroidAudioPluginFactory* factory, size_t index) {
    auto& test = cases[index];
    auto plugin = factory->instantiate(factory, ("lv2:" + pluginUri(index)).c_str(), &host);
    check(plugin != nullptr, test.name + ": instantiated");
    channelCount = (int32_t) test.designations.size();
    auto ext = (aap_buses_extension_t*) plugin->get_extension(plugin, AAP_BUSES_EXTENSION_URI);
    for (auto direction : {AAP_PORT_DIRECTION_INPUT, AAP_PORT_DIRECTION_OUTPUT}) {
        check(ext->get_bus_count(ext, plugin, AAP_BUS_KIND_AUDIO, direction) == 1, test.name + ": one bus");
        auto bus = ext->get_bus(ext, plugin, AAP_BUS_KIND_AUDIO, direction, 0);
        check(bus.channel_count == channelCount, test.name + ": channel count");
        check(test.tag == bus.layout, test.name + ": expected layout '" + test.tag + "' but got '" + bus.layout + "'");
    }

    audio.assign(channelCount * 2, std::vector<float>(FRAMES));
    for (int32_t ch = 0; ch < channelCount; ch++)
        std::fill(audio[ch].begin(), audio[ch].end(), (float) (ch + 1));
    auto buffer = makeBuffer();
    plugin->prepare(plugin, 48000, &buffer);
    plugin->activate(plugin);
    plugin->process(plugin, &buffer, FRAMES, 0);
    for (int32_t ch = 0; ch < channelCount; ch++)
        for (auto sample : audio[channelCount + ch])
            check(sample == (float) ((ch + 1) * 100 + test.channel_ports[ch]),
                  test.name + ": channel " + std::to_string(ch) + " got " + std::to_string(sample));
    plugin->deactivate(plugin);
    factory->release(factory, plugin);
}
}

int main(int argc, char** argv) {
    std::string bundles{argv[1]};
    writeBundle(bundles + "/bus-layouts-probe.lv2");
    setenv("LV2_PATH", bundles.c_str(), 1);
    auto factory = GetAndroidAudioPluginFactoryLV2Bridge();
    try {
        for (size_t i = 0; i < cases.size(); i++)
            run(factory, i);
    } catch (const std::exception& e) {
        fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
    puts("PASS: LV2 channel designations become AAP layout tags, with the channels in AAP order");
    return 0;
}
