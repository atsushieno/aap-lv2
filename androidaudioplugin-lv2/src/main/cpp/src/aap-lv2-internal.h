#ifndef AAP_LV2_INTERNAL_INCLUDED
#define AAP_LV2_INTERNAL_INCLUDED 1

#include <unistd.h>
#include <dlfcn.h>
#include <cmath>
#include <ctime>
#include <cstring>
#include <cassert>
#include <memory>
#include <algorithm>
#include <array>
#include <vector>
#include <map>
#include <limits>
#include <optional>
#include <string>

#include <aap/core/local_logging.h>
#include <aap/android-audio-plugin.h>
#include <aap/ext/midi.h>
#include <aap/ext/parameters.h>
#include <atomic>
#include <aap/ext/presets.h>
#include <aap/ext/offline-rendering.h>
#include <aap/ext/state.h>
#include <aap/ext/plugin-info.h>
#include <aap/ext/buses.h>
#include <aap/ext/latency.h>
#include <aap/ext/tail.h>
#include <aap/ext/logging.h>
#include <aap/core/realtime.h>

#include "symap.h"
#include "zix/sem.h"
#include "zix/ring.h"
#include "zix/thread.h"

#include <lilv/lilv.h>
#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/atom/forge.h>
#include <lv2/urid/urid.h>
#include <lv2/midi/midi.h>
#include <lv2/time/time.h>
#include <lv2/patch/patch.h>
#include <lv2/worker/worker.h>
#include <lv2/log/log.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/options/options.h>
#include <lv2/port-props/port-props.h>
#include <lv2/state/state.h>
#include <lv2/presets/presets.h>
#include <lv2/resize-port/resize-port.h>
#include <lv2/port-groups/port-groups.h>
#include <lv2/patch/patch.h>

#include "cmidi2.h"


#define AAP_LV2_LOG_PERF 0

#define AAP_LV2_TAG "aap-lv2"

enum AAPLV2InstanceState {
    AAP_LV2_INSTANCE_STATE_INITIAL = 1,
    AAP_LV2_INSTANCE_STATE_PREPARED,
    AAP_LV2_INSTANCE_STATE_ACTIVE,
    AAP_LV2_INSTANCE_STATE_TERMINATING,
    AAP_LV2_INSTANCE_STATE_ERROR
};

namespace aaplv2bridge {

// Forwards to the AAP logging host extension (see aap-lv2-extensions.cpp). The handle is the plugin context.
int log_vprintf(LV2_Log_Handle handle, LV2_URID type, const char *fmt, va_list ap);

inline int log_printf(LV2_Log_Handle handle, LV2_URID type, const char *fmt, ...) {
    va_list ap;
    va_start (ap, fmt);
    int ret = log_vprintf(handle, type, fmt, ap);
    va_end (ap);
    return ret;
}


class AAPLV2PluginContextStatics {
public:
    explicit AAPLV2PluginContextStatics(LilvWorld *world) {
        audio_port_uri_node = lilv_new_uri(world, LV2_CORE__AudioPort);
        control_port_uri_node = lilv_new_uri(world, LV2_CORE__ControlPort);
        input_port_uri_node = lilv_new_uri(world, LV2_CORE__InputPort);
        output_port_uri_node = lilv_new_uri(world, LV2_CORE__OutputPort);
        default_uri_node = lilv_new_uri(world, LV2_CORE__default);
        atom_port_uri_node = lilv_new_uri(world, LV2_ATOM__AtomPort);
        midi_event_uri_node = lilv_new_uri(world, LV2_MIDI__MidiEvent);
        time_position_uri_node = lilv_new_uri(world, LV2_TIME__Position);
        patch_message_uri_node = lilv_new_uri(world, LV2_PATCH__Message);
        work_interface_uri_node = lilv_new_uri(world, LV2_WORKER__interface);
        resize_port_minimum_size_node = lilv_new_uri(world, LV2_RESIZE_PORT__minimumSize);
        presets_preset_node = lilv_new_uri(world, LV2_PRESETS__Preset);
        toggled_uri_node = lilv_new_uri (world, LV2_CORE__toggled);
        integer_uri_node = lilv_new_uri (world, LV2_CORE__integer);
        discrete_cv_uri_node = lilv_new_uri(world, LV2_PORT_PROPS__discreteCV);
        rdfs_label_node = lilv_new_uri(world, LILV_NS_RDFS "label");
        free_wheeling_uri_node = lilv_new_uri(world, LV2_CORE__freeWheeling);
        latency_uri_node = lilv_new_uri(world, LV2_CORE__latency);
        reports_latency_uri_node = lilv_new_uri(world, LV2_CORE__reportsLatency);
    }

    ~AAPLV2PluginContextStatics() {
        lilv_node_free(audio_port_uri_node);
        lilv_node_free(control_port_uri_node);
        lilv_node_free(atom_port_uri_node);
        lilv_node_free(input_port_uri_node);
        lilv_node_free(output_port_uri_node);
        lilv_node_free(midi_event_uri_node);
        lilv_node_free(time_position_uri_node);
        lilv_node_free(patch_message_uri_node);
        lilv_node_free(work_interface_uri_node);
        lilv_node_free(resize_port_minimum_size_node);
        lilv_node_free(presets_preset_node);
        lilv_node_free(rdfs_label_node);
        lilv_node_free(free_wheeling_uri_node);
        lilv_node_free(latency_uri_node);
        lilv_node_free(reports_latency_uri_node);
    }

    LilvNode *audio_port_uri_node, *control_port_uri_node, *atom_port_uri_node,
            *input_port_uri_node, *output_port_uri_node,
            *default_uri_node,
            *toggled_uri_node, *integer_uri_node,
            *discrete_cv_uri_node,
            *midi_event_uri_node, *time_position_uri_node, *patch_message_uri_node,
            *resize_port_minimum_size_node, *presets_preset_node,
            *work_interface_uri_node, *rdfs_label_node, *free_wheeling_uri_node,
            *latency_uri_node, *reports_latency_uri_node;
};

class AAPLV2PluginContext;

typedef AAPLV2PluginContext Jalv;


// imported from jalv
typedef struct {
    Jalv *ctx;       ///< Pointer back to AAPLV2PluginContext
    ZixRing *requests{nullptr};   ///< Requests to the worker
    ZixRing *responses{nullptr};  ///< Responses from the worker
    void *response;   ///< Worker response buffer
    ZixSem sem;        ///< Worker semaphore
    ZixThread thread;     ///< Worker thread
    const LV2_Worker_Interface *iface{nullptr};      ///< Plugin worker interface
    bool threaded;   ///< Run work in another thread
} JalvWorker;

void
jalv_worker_emit_responses(JalvWorker *worker, LilvInstance *instance);


class AAPLv2PluginFeatures {
public:
    LV2_URID_Map urid_map_feature_data;
    LV2_URID_Unmap urid_unmap_feature_data;
    LV2_Worker_Schedule worker_schedule_data{};
    LV2_Worker_Schedule state_worker_schedule_data{};
    LV2_Log_Log logData{nullptr, log_printf, log_vprintf};

    const int minBlockLengthValue = 128;
    // FIXME: this should not be a magic number, but lowering the value causes aap-sfizz crash.
    //  Needs some investigation.
    const int maxBlockLengthValue = 4096;
    LV2_Options_Option minBlockLengthOption;
    LV2_Options_Option maxBlockLengthOption;
    std::array<LV2_Options_Option, 3> options{};

    LV2_Feature mapFeature{LV2_URID__map, &urid_map_feature_data};
    LV2_Feature unmapFeature{LV2_URID__unmap, &urid_unmap_feature_data};
    LV2_Feature logFeature{LV2_LOG__log, &logData};
    LV2_Feature bufSizeFeature{LV2_BUF_SIZE__boundedBlockLength, nullptr};
    LV2_Feature optionsFeature{LV2_OPTIONS__options, nullptr};
    LV2_Feature workerFeature{LV2_WORKER__schedule, &worker_schedule_data};
    LV2_Feature stateWorkerFeature{LV2_WORKER__schedule, &state_worker_schedule_data};
    LV2_Feature threadSafeRestoreFeature{LV2_STATE__threadSafeRestore, nullptr};
};

void *aap_lv2_plugin_get_extension(AndroidAudioPlugin *plugin, const char *uri);

struct AAPLV2URIDs {
    LV2_URID urid_atom_int_type{0}, urid_atom_long_type{0}, urid_atom_double_type{0},
            urid_atom_sequence_type{0},
            urid_midi_event_type{0},
            urid_time_frame{0},
            urid_time_position{0},
            urid_time_beats_per_minute{0},
            urid_time_beats_per_bar{0},
            urid_time_beat_unit{0},
            urid_atom_float_type{0},
            urid_patch_set{0},
            urid_patch_property{0},
            urid_log_error{0},
            urid_log_warning{0},
            urid_log_trace{0};
};

class AAPLV2PortMappings {
public:
    int32_t aap_midi_in_port{-1};
    int32_t aap_midi_out_port{-1};
    std::map<int32_t, int32_t> aap_to_lv2_portmap{};
    std::map<int32_t, int32_t> lv2_to_aap_portmap{};
    std::map<uint32_t, int32_t> lv2_index_to_port{};
    std::map<int32_t, int32_t> ump_group_to_atom_in_port{};
    std::map<int32_t, int32_t> atom_out_port_to_ump_group{};
    std::vector<int32_t> lv2_time_input_ports{};
    int32_t lv2_patch_in_port{-1};
    int32_t lv2_patch_out_port{-1};
};

struct AAPLV2ChannelLayout {
    std::string tag;
    std::vector<size_t> channel_order;
};

inline AAPLV2ChannelLayout resolveChannelLayout(const std::vector<std::string>& portDesignations) {
    static const std::vector<std::pair<std::string, std::vector<std::string>>> aapLayouts{
        {"mono", {LV2_PORT_GROUPS__center}},
        {"stereo", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right}},
        {"lcr", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right, LV2_PORT_GROUPS__center}},
        {"quad", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right,
                  LV2_PORT_GROUPS__rearLeft, LV2_PORT_GROUPS__rearRight}},
        {"quad", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right,
                  LV2_PORT_GROUPS__sideLeft, LV2_PORT_GROUPS__sideRight}},
        {"5.1", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right,
                 LV2_PORT_GROUPS__center, LV2_PORT_GROUPS__lowFrequencyEffects,
                 LV2_PORT_GROUPS__rearLeft, LV2_PORT_GROUPS__rearRight}},
        {"5.1", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right,
                 LV2_PORT_GROUPS__center, LV2_PORT_GROUPS__lowFrequencyEffects,
                 LV2_PORT_GROUPS__sideLeft, LV2_PORT_GROUPS__sideRight}},
        {"7.1", {LV2_PORT_GROUPS__left, LV2_PORT_GROUPS__right,
                 LV2_PORT_GROUPS__center, LV2_PORT_GROUPS__lowFrequencyEffects,
                 LV2_PORT_GROUPS__rearLeft, LV2_PORT_GROUPS__rearRight,
                 LV2_PORT_GROUPS__sideLeft, LV2_PORT_GROUPS__sideRight}},
    };

    for (auto& [tag, aapChannels] : aapLayouts) {
        if (aapChannels.size() != portDesignations.size() ||
            !std::is_permutation(aapChannels.begin(), aapChannels.end(), portDesignations.begin()))
            continue;
        AAPLV2ChannelLayout ret{tag, {}};
        for (auto& channel : aapChannels)
            ret.channel_order.emplace_back(
                    std::find(portDesignations.begin(), portDesignations.end(), channel) - portDesignations.begin());
        return ret;
    }

    AAPLV2ChannelLayout portOrder{};
    for (size_t i = 0; i < portDesignations.size(); i++)
        portOrder.channel_order.emplace_back(i);
    const bool areAllDesignated = std::all_of(portDesignations.begin(), portDesignations.end(), [](auto& designation) {
        return designation.rfind(LV2_PORT_GROUPS_PREFIX, 0) == 0;
    });
    if (areAllDesignated && portDesignations.size() > 1)
        portOrder.tag = "discrete(" + std::to_string(portDesignations.size()) + ")";
    return portOrder;
}

// An AAP audio bus made of LV2 audio ports (see AAPLV2PluginContext::buildAudioBuses()).
struct AAPLV2AudioBus {
    uint32_t id;
    std::string name;
    // LV2 port indices, in channel order.
    std::vector<uint32_t> lv2_ports;
    std::string layout;
};

struct AAPPresetAndLv2Binary {
    aap_preset_t preset;
    void* data;
    AAPPresetAndLv2Binary(aap_preset_t preset, void* data)
            : preset(preset), data(data) {
    }
};

class AAPLV2PluginContext {
public:
    AAPLV2PluginContext(AndroidAudioPluginHost *host, AAPLV2PluginContextStatics *statics,
                        LilvWorld *world,
                        const LilvPlugin *plugin, const char *pluginUniqueId)
            : aap_host(host), statics(statics), world(world), plugin(plugin),
              aap_plugin_id(pluginUniqueId) {
        symap = symap_new();
        // They don't have default assignment...
        worker.threaded = false;
        state_worker.threaded = false;

        auto freeWheelingPort = lilv_plugin_get_port_by_designation(plugin, statics->input_port_uri_node, statics->free_wheeling_uri_node);
        if (freeWheelingPort && IS_CONTROL_PORT(plugin, freeWheelingPort))
            free_wheeling_port = (int32_t) lilv_port_get_index(plugin, freeWheelingPort);
        // LV2 plugins report latency on one control output port, by designation or port property.
        auto latencyPort = lilv_plugin_get_port_by_designation(plugin, statics->output_port_uri_node, statics->latency_uri_node);
        for (uint32_t p = 0; !latencyPort && p < lilv_plugin_get_num_ports(plugin); p++) {
            auto port = lilv_plugin_get_port_by_index(plugin, p);
            if (IS_OUTPUT_PORT(plugin, port) && lilv_port_has_property(plugin, port, statics->reports_latency_uri_node))
                latencyPort = port;
        }
        if (latencyPort && IS_CONTROL_PORT(plugin, latencyPort) && IS_OUTPUT_PORT(plugin, latencyPort))
            latency_port = (int32_t) lilv_port_get_index(plugin, latencyPort);
        auto isLiveNode = lilv_new_uri(world, LV2_CORE__isLive);
        realtime_processing_required = lilv_plugin_has_feature(plugin, isLiveNode);
        lilv_node_free(isLiveNode);
        buildParameterList();
        buildAudioBuses();
    }

    ~AAPLV2PluginContext() {
        for (auto &p: presets)
            if (p->data)
                free(p->data);
        releasePortBuffers();
        if (control_buffer_pointers)
            free(control_buffer_pointers);
        symap_free(symap);
    }

    int32_t instance_state{AAP_LV2_INSTANCE_STATE_INITIAL};
    AndroidAudioPluginHost *aap_host;
    AAPLV2PluginContextStatics *statics;
    AAPLv2PluginFeatures features;
    AAPLV2URIDs urids;
    AAPLV2PortMappings mappings;
    LilvWorld *world;
    const LilvPlugin *plugin;
    LilvInstance *instance{nullptr};
    std::string aap_plugin_id{};
    int32_t sample_rate{48000};
    // The lv2:freeWheeling control input port. Only the offline rendering extension assigns it;
    // it is neither a parameter nor a part of the state.
    int32_t free_wheeling_port{-1};
    // Offline, worker requests run inside run(), so that the results land on a repeatable block.
    bool offline_mode{false};
    bool realtime_processing_required{false};
    // Requests the worker thread has not finished. An offline block waits for them first.
    std::atomic<int32_t> worker_requests_pending{0};

    // The lv2:latency (lv2:reportsLatency) control output port. run() writes the latency there.
    int32_t latency_port{-1};
    // The latency that run() last reported. The host is notified when it changes.
    std::atomic<int32_t> last_latency{0};
    // notify_latency_changed() is RT-unsafe, so this thread sends what run() detects.
    ZixSem latency_sem{};
    ZixThread latency_thread{};
    bool latency_thread_started{false};
    std::atomic<bool> latency_notify_pending{false};
    std::atomic<bool> latency_thread_exit{false};

    // The value on the latency port, as whole samples. 0 until the first run().
    int32_t getLatencyInSamples() {
        if (latency_port < 0 || !control_buffer_pointers)
            return 0;
        auto value = control_buffer_pointers[latency_port];
        return value > 0 ? (int32_t) std::lround(value) : 0; // also NaN
    }

    // Called after run(), on the audio thread. It only wakes the notifier thread.
    void detectLatencyChange() {
        if (latency_port < 0)
            return;
        auto latency = getLatencyInSamples();
        if (last_latency.exchange(latency) == latency)
            return;
        if (latency_thread_started && !latency_notify_pending.exchange(true))
            zix_sem_post(&latency_sem);
    }

    aap_buffer_t *cached_buffer{nullptr};

    // LV2 audio ports that have no AAP port buffer are connected to them.
    void *dummy_raw_buffer{nullptr}; // outputs
    void *dummy_input_buffer{nullptr}; // inputs; always silent

    // Releases what allocatePortBuffers() allocated, so that it can run again when the plugin is
    // prepared again (e.g. with another bus layout or buffer size).
    void releasePortBuffers() {
        for (auto p : atom_inputs)
            free(p.second);
        atom_inputs.clear();
        atom_forges_in.clear();
        atom_input_frames.clear();
        for (auto p : midi_atom_outputs)
            free(p.second);
        midi_atom_outputs.clear();
        for (auto p : explicitly_allocated_port_buffers)
            free(p.second);
        explicitly_allocated_port_buffers.clear();
        explicit_port_buffer_sizes.clear();
        free(dummy_raw_buffer);
        dummy_raw_buffer = nullptr;
        free(dummy_input_buffer);
        dummy_input_buffer = nullptr;
        mappings = AAPLV2PortMappings{};
        cached_buffer = nullptr;
    }

    // AAP audio buses, for each direction (0: input, 1: output). The first one is the main bus.
    std::array<std::vector<AAPLV2AudioBus>, 2> audio_buses{};

    // Builds audio buses from LV2 audio ports and port groups: the pg:mainInput / pg:mainOutput
    // group (otherwise the ungrouped ports, otherwise the first group) is the main bus, and the
    // other groups (and the ungrouped ports) are aux buses. Channels follow the LV2 port order.
    void buildAudioBuses() {
        auto groupNode = lilv_new_uri(world, LV2_PORT_GROUPS__group);
        auto sideChainOfNode = lilv_new_uri(world, LV2_PORT_GROUPS__sideChainOf);
        auto nameNode = lilv_new_uri(world, LV2_CORE__name);
        auto designationNode = lilv_new_uri(world, LV2_CORE__designation);
        for (int d = 0; d < 2; d++) {
            auto directionNode = d == 0 ? statics->input_port_uri_node : statics->output_port_uri_node;
            // group URI ("" for ungrouped ports) and its ports, in the order of first appearance
            std::vector<std::pair<std::string, std::vector<uint32_t>>> groups{};
            for (uint32_t i = 0, n = lilv_plugin_get_num_ports(plugin); i < n; i++) {
                auto port = lilv_plugin_get_port_by_index(plugin, i);
                if (!lilv_port_is_a(plugin, port, statics->audio_port_uri_node) ||
                    !lilv_port_is_a(plugin, port, directionNode))
                    continue;
                std::string group{};
                if (auto values = lilv_port_get_value(plugin, port, groupNode)) {
                    if (lilv_nodes_size(values) > 0 && lilv_node_is_uri(lilv_nodes_get_first(values)))
                        group = lilv_node_as_uri(lilv_nodes_get_first(values));
                    lilv_nodes_free(values);
                }
                auto it = std::find_if(groups.begin(), groups.end(), [&](auto& g) { return g.first == group; });
                if (it == groups.end())
                    groups.emplace_back(group, std::vector<uint32_t>{i});
                else
                    it->second.emplace_back(i);
            }
            if (groups.empty())
                continue;

            std::string mainGroup{};
            auto mainNode = lilv_new_uri(world, d == 0 ? LV2_PORT_GROUPS__mainInput : LV2_PORT_GROUPS__mainOutput);
            if (auto values = lilv_plugin_get_value(plugin, mainNode)) {
                if (lilv_nodes_size(values) > 0 && lilv_node_is_uri(lilv_nodes_get_first(values)))
                    mainGroup = lilv_node_as_uri(lilv_nodes_get_first(values));
                lilv_nodes_free(values);
            }
            lilv_node_free(mainNode);
            auto main = std::find_if(groups.begin(), groups.end(), [&](auto& g) { return g.first == mainGroup; });
            if (main != groups.end() && main != groups.begin())
                std::rotate(groups.begin(), main, main + 1);

            for (size_t k = 0; k < groups.size(); k++) {
                auto& group = groups[k];
                std::string name{};
                bool sideChain = false;
                if (!group.first.empty()) {
                    auto groupUri = lilv_new_uri(world, group.first.c_str());
                    for (auto labelNode : {nameNode, statics->rdfs_label_node}) {
                        if (!name.empty())
                            break;
                        if (auto label = lilv_world_get(world, groupUri, labelNode, nullptr)) {
                            name = lilv_node_as_string(label);
                            lilv_node_free(label);
                        }
                    }
                    if (auto target = lilv_world_get(world, groupUri, sideChainOfNode, nullptr)) {
                        sideChain = true;
                        lilv_node_free(target);
                    }
                    lilv_node_free(groupUri);
                }
                if (name.empty())
                    name = k == 0 ? (d == 0 ? "Audio In" : "Audio Out") :
                           sideChain ? "Sidechain" : (d == 0 ? "Aux In " : "Aux Out ") + std::to_string(k);
                std::vector<std::string> designations{};
                for (auto index : group.second) {
                    auto designation = lilv_port_get(plugin, lilv_plugin_get_port_by_index(plugin, index), designationNode);
                    designations.emplace_back(designation && lilv_node_is_uri(designation) ? lilv_node_as_uri(designation) : "");
                    lilv_node_free(designation);
                }
                auto layout = resolveChannelLayout(designations);
                std::vector<uint32_t> channelPorts{};
                for (auto i : layout.channel_order)
                    channelPorts.emplace_back(group.second[i]);
                audio_buses[d].emplace_back(AAPLV2AudioBus{(uint32_t) (d * 0x100 + k), name, channelPorts, layout.tag});
            }
        }
        lilv_node_free(groupNode);
        lilv_node_free(sideChainOfNode);
        lilv_node_free(nameNode);
        lilv_node_free(designationNode);
    }

    // a ControlPort points to single float value, which can be stored in an array.
    float *control_buffer_pointers{nullptr};
    // We store ResizePort::minimumSize here, to specify sufficient Atom buffer size
    // (not to allocate local memory; it is passed as a shared memory by the local service host).
    std::map<int32_t, size_t> explicit_port_buffer_sizes{};
    // FIXME: make it a simple array so that we don't have to iterate over in every `process()`.
    std::map<int32_t, void *> explicitly_allocated_port_buffers{};
    int32_t atom_buffer_size = 0x1000;
    // They receive the Atom events that were translated from AAP MIDI2 inputs.
    std::map<int32_t, LV2_Atom_Sequence *> atom_inputs{};
    // Their outputs have to be translated to AAP MIDI2 outputs.
    std::map<int32_t, LV2_Atom_Sequence *> midi_atom_outputs{};

    std::map<int32_t, LV2_Atom_Forge> atom_forges_in{};
    std::map<int32_t, LV2_Atom_Forge_Frame> atom_input_frames{};
    std::optional<float> host_tempo;
    int32_t host_meter_numerator{0};
    int32_t host_meter_denominator{0};
    std::map<int32_t, LV2_Atom_Forge> midi_forges_out{};
    LV2_Atom_Forge patch_forge_in{};
    LV2_Atom_Forge patch_forge_out{};

    std::vector<std::unique_ptr<AAPPresetAndLv2Binary>> presets{};

    std::vector<aap_parameter_info_t*> aapParams{};
    std::map<int32_t,int32_t> aapParamIdToEnumIndex{};
    std::vector<aap_parameter_enum_t*> aapEnums{};
    std::vector<float> last_emitted_parameter_values{};
    bool emit_all_parameter_values{true};

    std::array<LV2_Feature*, 7> stateFeaturesList() {
        return {{
                &features.mapFeature,
                &features.unmapFeature,
                &features.logFeature,
                &features.optionsFeature,
                &features.threadSafeRestoreFeature,
                &features.stateWorkerFeature,
                nullptr
        }};
    }

    void registerParameter(const LilvPlugin* plugin, const LilvPort* port) {
        aap_parameter_info_t info{0, {}, {}, 0, 1, 0, 0};
        info.path[0] = '\0';
        info.stable_id = static_cast<int16_t>(lilv_port_get_index(plugin, port));
        auto nameMax = sizeof(info.display_name);
        auto nameNode = lilv_port_get_name(plugin, port);
        const char* paramName = lilv_node_as_string(nameNode);
        strncpy(info.display_name, paramName, nameMax);

        LilvNode *defNode{nullptr}, *minNode{nullptr}, *maxNode{nullptr}, *propertyTypeNode{nullptr};
        lilv_port_get_range(plugin, port, &defNode, &minNode, &maxNode);
        LilvNodes *portProps = lilv_port_get_properties(plugin, port);
        bool isInteger{false};
        bool isToggled{false};
        LILV_FOREACH(nodes, pp, portProps) {
            auto portProp = lilv_nodes_get(portProps, pp);
            if (lilv_node_equals(portProp, statics->integer_uri_node))
                isInteger = true;
            if (lilv_node_equals(portProp, statics->toggled_uri_node))
                isToggled = true;
        }
        if (isToggled) {
            info.default_value = defNode == nullptr ? 0 : lilv_node_as_float(defNode) > 0.0 ? 1 : 0;
            info.min_value = 0;
            info.max_value = 1;
        } else if (isInteger) {
            info.default_value = defNode == nullptr ? 0 : lilv_node_as_int(defNode);
            info.min_value = minNode == nullptr ? 0 : lilv_node_as_int(minNode);
            info.max_value = maxNode == nullptr ? 1 : lilv_node_as_int(maxNode);
        } else {
            info.default_value = defNode == nullptr ? 0 : lilv_node_as_float(defNode);
            info.min_value = minNode == nullptr ? 0 : lilv_node_as_float(minNode);
            info.max_value = maxNode == nullptr ? 1 : lilv_node_as_float(maxNode);
        }

        LilvScalePoints* scalePoints = lilv_port_get_scale_points(plugin, port);
        if (scalePoints != nullptr) {
            aapParamIdToEnumIndex[info.stable_id] = aapEnums.size();

            LILV_FOREACH(scale_points, spi, scalePoints) {
                auto sp = lilv_scale_points_get(scalePoints, spi);
                auto labelNode = lilv_scale_point_get_label(sp);
                auto valueNode = lilv_scale_point_get_value(sp);
                auto label = lilv_node_as_string(labelNode);
                auto value = lilv_node_as_float(valueNode);

                aap_parameter_enum_t e;
                e.value = value;
                strncpy(e.name, label, sizeof(e.name));
                aapEnums.emplace_back(new aap_parameter_enum_t(e));
            }
            lilv_scale_points_free(scalePoints);
        } else if (isToggled) {
            aapParamIdToEnumIndex[info.stable_id] = aapEnums.size();
            aap_parameter_enum_t t;
            t.value = 1;
            strncpy(t.name, "true", sizeof(t.name));
            aapEnums.emplace_back(new aap_parameter_enum_t(t));

            aap_parameter_enum_t f;
            f.value = 0;
            strncpy(f.name, "false", sizeof(f.name));
            aapEnums.emplace_back(new aap_parameter_enum_t(f));
        }
        aapParams.emplace_back(new aap_parameter_info_t(info));

        if(defNode) lilv_node_free(defNode);
        if(minNode) lilv_node_free(minNode);
        if(maxNode) lilv_node_free(maxNode);
        if(propertyTypeNode) lilv_node_free(propertyTypeNode);
    }

#define PORTCHECKER_SINGLE(_name_,_type_) inline bool _name_ (const LilvPlugin* plugin, const LilvPort* port) { return lilv_port_is_a (plugin, port, statics->_type_); }
#define PORTCHECKER_AND(_name_,_cond1_,_cond2_) inline bool _name_ (const LilvPlugin* plugin, const LilvPort* port) { return _cond1_ (plugin, port) && _cond2_ (plugin, port); }

        PORTCHECKER_SINGLE (IS_CONTROL_PORT, control_port_uri_node)
        PORTCHECKER_SINGLE (IS_AUDIO_PORT, audio_port_uri_node)
        PORTCHECKER_SINGLE (IS_INPUT_PORT, input_port_uri_node)
        PORTCHECKER_SINGLE (IS_OUTPUT_PORT, output_port_uri_node)
        PORTCHECKER_SINGLE (IS_ATOM_PORT, atom_port_uri_node)
        PORTCHECKER_AND (IS_AUDIO_IN, IS_AUDIO_PORT, IS_INPUT_PORT)
        PORTCHECKER_AND (IS_AUDIO_OUT, IS_AUDIO_PORT, IS_OUTPUT_PORT)

    void buildParameterList() {
        aapParams.clear();
        aapParamIdToEnumIndex.clear();
        aapEnums.clear();

        for (uint32_t p = 0; p < lilv_plugin_get_num_ports(plugin); p++) {
            auto port = lilv_plugin_get_port_by_index(plugin, p);
            if (!IS_CONTROL_PORT(plugin, port) || (int32_t) p == free_wheeling_port)
                continue;
            registerParameter(plugin, port);
        }
    }

    int32_t getAAPParameterCount() { return aapParams.size(); }
    aap_parameter_info_t getAAPParameterInfo(int index) { return *aapParams[index]; }
    void markAllParameterValuesDirty() {
        emit_all_parameter_values = true;
        last_emitted_parameter_values.assign(
                lilv_plugin_get_num_ports(plugin),
                std::numeric_limits<float>::quiet_NaN());
    }
    double getAAPParameterProperty(int32_t parameterId, int32_t propertyId) {
        for (auto info: aapParams) {
            if (info->stable_id == parameterId) {
                switch (propertyId) {
                    case AAP_PARAMETER_PROPERTY_MIN_VALUE:
                        return info->min_value;
                    case AAP_PARAMETER_PROPERTY_MAX_VALUE:
                        return info->max_value;
                    case AAP_PARAMETER_PROPERTY_DEFAULT_VALUE:
                        return info->default_value;
                    case AAP_PARAMETER_PROPERTY_IS_DISCRETE: {
                        auto port = lilv_plugin_get_port_by_index(plugin, parameterId);
                        auto value = lilv_port_get_value(plugin, port, statics->discrete_cv_uri_node);
                        if (value != nullptr)
                            return lilv_node_as_float((LilvNode*) value);
                    }
                        // LV2 does not have it (yet?)
                    case AAP_PARAMETER_PROPERTY_PRIORITY:
                        return 0;
                }
            }
        }
        return 0;
    }
    int32_t getAAPEnumerationCount(int32_t parameterId) {
        auto port = lilv_plugin_get_port_by_index(plugin, parameterId);
        LilvScalePoints* scalePoints = lilv_port_get_scale_points(plugin, port);
        return scalePoints != nullptr ? lilv_scale_points_size(scalePoints) : 0;
    }
    aap_parameter_enum_t getAAPEnumeration(int32_t parameterId, int32_t enumIndex) {
        int32_t baseIndex = aapParamIdToEnumIndex[parameterId];
        return *aapEnums[baseIndex + enumIndex];
    }


    // from jalv codebase
    Symap *symap{nullptr};          ///< URI map
    ZixSem symap_lock;     ///< Lock for URI map
    JalvWorker worker;         ///< Worker thread implementation
    JalvWorker state_worker;   ///< Synchronous worker for state restore
    ZixSem work_lock;      ///< Lock for plugin work() method
    bool safe_restore{false};   ///< Plugin restore() is thread-safe
    bool exit{false};
};

static LV2_URID
map_uri(LV2_URID_Map_Handle handle,
        const char *uri) {
    auto ctx = (AAPLV2PluginContext *) handle;
    zix_sem_wait(&ctx->symap_lock);
    const LV2_URID id = symap_map(ctx->symap, uri);
    zix_sem_post(&ctx->symap_lock);
    return id;
}

static const char *
unmap_uri(LV2_URID_Unmap_Handle handle,
          LV2_URID urid) {
    auto ctx = (AAPLV2PluginContext *) handle;
    zix_sem_wait(&ctx->symap_lock);
    const char *uri = symap_unmap(ctx->symap, urid);
    zix_sem_post(&ctx->symap_lock);
    return uri;
}


// AAP extensions

size_t aap_lv2_get_state_size(aap_state_extension_t* ext, AndroidAudioPlugin* plugin);

void aap_lv2_get_state(aap_state_extension_t* ext, AndroidAudioPlugin* plugin, aap_state_t *input);

void aap_lv2_set_state(aap_state_extension_t* ext, AndroidAudioPlugin* plugin, aap_state_t *input);

int32_t aap_lv2_get_preset_count(aap_presets_extension_t* ext, AndroidAudioPlugin* plugin);

int32_t aap_lv2_get_preset_data_size(aap_presets_extension_t* ext, AndroidAudioPlugin* plugin, int32_t index);

void aap_lv2_get_preset(aap_presets_extension_t* ext, AndroidAudioPlugin* plugin, int32_t index, aap_preset_t *destination, aapxs_completion_callback, void*);

void aap_lv2_set_preset_index(aap_presets_extension_t* ext, AndroidAudioPlugin* plugin, int32_t index);

void aap_lv2_plugin_prepare(AndroidAudioPlugin *plugin, int32_t sampleRate, aap_buffer_t *buffer);

void aap_lv2_plugin_activate(AndroidAudioPlugin *plugin);

void aap_lv2_plugin_process(AndroidAudioPlugin *plugin,
                            aap_buffer_t *buffer,
                            int32_t frameCount,
                            int64_t timeoutInNanoseconds);

void aap_lv2_plugin_deactivate(AndroidAudioPlugin *plugin);

}

#endif // ifndef AAP_LV2_INTERNAL_INCLUDED
