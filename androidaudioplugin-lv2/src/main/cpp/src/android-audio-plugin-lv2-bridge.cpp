
#include "aap-lv2-internal.h"
#if ANDROID
#include <android/trace.h>
#endif

namespace aaplv2bridge {

#define PORTCHECKER_SINGLE(_name_, _type_) inline bool _name_ (AAPLV2PluginContext *ctx, const LilvPlugin* plugin, const LilvPort* port) { return lilv_port_is_a (plugin, port, ctx->statics->_type_); }
#define PORTCHECKER_AND(_name_, _cond1_, _cond2_) inline bool _name_ (AAPLV2PluginContext *ctx, const LilvPlugin* plugin, const LilvPort* port) { return _cond1_ (ctx, plugin, port) && _cond2_ (ctx, plugin, port); }

PORTCHECKER_SINGLE (IS_AUDIO_PORT, audio_port_uri_node)

PORTCHECKER_SINGLE (IS_INPUT_PORT, input_port_uri_node)

PORTCHECKER_SINGLE (IS_OUTPUT_PORT, output_port_uri_node)

PORTCHECKER_SINGLE (IS_CONTROL_PORT, control_port_uri_node)

PORTCHECKER_SINGLE (IS_ATOM_PORT, atom_port_uri_node)

PORTCHECKER_AND (IS_AUDIO_IN, IS_AUDIO_PORT, IS_INPUT_PORT)

PORTCHECKER_AND (IS_AUDIO_OUT, IS_AUDIO_PORT, IS_OUTPUT_PORT)

PORTCHECKER_AND (IS_CONTROL_IN, IS_CONTROL_PORT, IS_INPUT_PORT)

PORTCHECKER_AND (IS_CONTROL_OUT, IS_CONTROL_PORT, IS_OUTPUT_PORT)

PORTCHECKER_AND (IS_ATOM_IN, IS_ATOM_PORT, IS_INPUT_PORT)

PORTCHECKER_AND (IS_ATOM_OUT, IS_ATOM_PORT, IS_OUTPUT_PORT)

static size_t getAtomPortBufferSize(AAPLV2PluginContext* ctx, int32_t port) {
    auto explicitSize = ctx->explicit_port_buffer_sizes.find(port);
    if (explicitSize != ctx->explicit_port_buffer_sizes.end())
        return explicitSize->second;
    return ctx->atom_buffer_size;
}

void resetEventAtomBuffers(AAPLV2PluginContext* ctx, aap_buffer_t* buffer, std::map<int32_t, LV2_Atom_Sequence*> &map, bool isInput) {
    for (auto p : map) {
        lv2_atom_sequence_clear(p.second);
        auto bufferSize = getAtomPortBufferSize(ctx, p.first);
        auto *forge = isInput ? &ctx->atom_forges_in[p.first] : &ctx->midi_forges_out[p.first];
        lv2_atom_forge_set_buffer(forge, (uint8_t *) p.second, bufferSize);
        if (isInput)
            continue;

        LV2_Atom_Forge_Frame frame;
        lv2_atom_forge_sequence_head(forge, &frame, ctx->urids.urid_time_frame);
        lv2_atom_forge_pop(forge, &frame);
    }
}

void resetPatchAtomBuffer(AAPLV2PluginContext* ctx, aap_buffer_t* buffer, int32_t port) {
    if (port < 0)
        return;
    auto buf = ctx->explicitly_allocated_port_buffers[port];
    if (!buf)
        buf = buffer->get_buffer(buffer, ctx->mappings.lv2_to_aap_portmap[port]);
    auto seq = static_cast<LV2_Atom_Sequence*>(buf);
    lv2_atom_sequence_clear(seq);
    auto bufferSize = getAtomPortBufferSize(ctx, port);
    seq->atom.size = bufferSize - sizeof(LV2_Atom);
}

void allocatePortBuffers(AndroidAudioPlugin *plugin, aap_buffer_t *buffer) {
    auto ctx = (AAPLV2PluginContext *) plugin->plugin_specific;
    auto lilvPlugin = ctx->plugin;
    auto instance = ctx->instance;

    assert(buffer != nullptr);

    uint32_t numLV2Ports = lilv_plugin_get_num_ports(lilvPlugin);

    // It may be prepared again.
    ctx->releasePortBuffers();

    auto aapPluginExt = (aap_host_plugin_info_extension_t *) ctx->aap_host->get_extension(
            ctx->aap_host, AAP_PLUGIN_INFO_EXTENSION_URI);
    assert(aapPluginExt);
    auto aapPluginInfo = aapPluginExt->get(aapPluginExt, ctx->aap_host, ctx->aap_plugin_id.c_str());
    for (int i = 0; i < aapPluginInfo.get_port_count(&aapPluginInfo); i++) {
        auto portInfo = aapPluginInfo.get_port(&aapPluginInfo, i);
        if (portInfo.content_type(&portInfo) == AAP_CONTENT_TYPE_MIDI2) {
            if (portInfo.direction(&portInfo) == AAP_PORT_DIRECTION_INPUT)
                ctx->mappings.aap_midi_in_port = i;
            else
                ctx->mappings.aap_midi_out_port = i;
        }
    }
    if (ctx->mappings.aap_midi_in_port >= 0)
        ctx->atom_buffer_size = std::max(
                ctx->atom_buffer_size,
                buffer->get_buffer_size(buffer, ctx->mappings.aap_midi_in_port));
    if (ctx->mappings.aap_midi_out_port >= 0)
        ctx->atom_buffer_size = std::max(
                ctx->atom_buffer_size,
                buffer->get_buffer_size(buffer, ctx->mappings.aap_midi_out_port));

    if (!ctx->dummy_raw_buffer)
        ctx->dummy_raw_buffer = calloc(buffer->num_frames(buffer) * sizeof(float), 1);
    if (!ctx->dummy_input_buffer)
        ctx->dummy_input_buffer = calloc(buffer->num_frames(buffer) * sizeof(float), 1);

    // The k-th LV2 audio port of a direction in bus channel order is mapped to the k-th AAP audio
    // port of the same direction. In bus mode, AAP audio ports are exactly the bus channels.
    // Without a counterpart (e.g. a host that assumed the default stereo ports), it is unmapped.
    std::array<std::vector<int32_t>, 2> aapAudioPorts{};
    for (int i = 0; i < aapPluginInfo.get_port_count(&aapPluginInfo); i++) {
        auto portInfo = aapPluginInfo.get_port(&aapPluginInfo, i);
        if (portInfo.content_type(&portInfo) == AAP_CONTENT_TYPE_AUDIO)
            aapAudioPorts[portInfo.direction(&portInfo) == AAP_PORT_DIRECTION_INPUT ? 0 : 1].emplace_back(i);
    }
    std::map<uint32_t, int32_t> lv2AudioToAAP{};
    for (int d = 0; d < 2; d++) {
        size_t next = 0;
        for (auto& bus : ctx->audio_buses[d])
            for (auto lv2Port : bus.lv2_ports) {
                lv2AudioToAAP[lv2Port] = next < aapAudioPorts[d].size() ? aapAudioPorts[d][next] : -1;
                next++;
            }
    }

    // (1) For ports that has rsz:minimumSize, we also allocate local buffer.
    //     And if it is not an Atom port, it always memcpy.
    // (2) We allocate memory locally for every LV2 Atom port, for both inputs and outputs.
    // (3) For control ports, they point to an element in `control_buffer_pointers`.
    //     They may receive parameter changes via AAP MIDI2 Assignable Controllers.
    //     They also have to be assigned default control values.
    // (4) For other ports, we assign audio pointer from `buffer` as they do not likely move at `process()`,
    //     and IF they indeed moved (we store `cached_buffer`), then we can call `connect_port()` at any time.

    // (3) ^
    // run() writes the latency port, so keep its last value for queries before the next run().
    float lastLatency = ctx->latency_port >= 0 && ctx->control_buffer_pointers ?
            ctx->control_buffer_pointers[ctx->latency_port] : 0.0f;
    if (ctx->control_buffer_pointers)
        free(ctx->control_buffer_pointers);
    ctx->control_buffer_pointers = static_cast<float *>(calloc(numLV2Ports, sizeof(float)));
    if (ctx->latency_port >= 0)
        ctx->control_buffer_pointers[ctx->latency_port] = lastLatency;
    ctx->markAllParameterValuesDirty();

    int32_t numLV2MidiInPorts = 0;
    int32_t numLV2MidiOutPorts = 0;
    ctx->mappings.aap_to_lv2_portmap.clear();
    for (int i = 0; i < numLV2Ports; i++) {
        ctx->mappings.lv2_to_aap_portmap[i] = -1;
        const LilvPort *lilvPort = lilv_plugin_get_port_by_index(lilvPlugin, i);

        if (IS_CONTROL_IN(ctx, lilvPlugin, lilvPort)) {
            auto defaultNode = lilv_port_get(lilvPlugin, lilvPort, ctx->statics->default_uri_node);
            if (defaultNode)
                ctx->control_buffer_pointers[i] = lilv_node_as_float(defaultNode);
            if (i == ctx->free_wheeling_port)
                ctx->control_buffer_pointers[i] = ctx->offline_mode ? 1.0f : 0.0f;
        }

        // Try to get rsz:minimumSize. If it exists, we have to allocate sufficient buffer.
        LilvNode *minimumSizeNode = lilv_port_get(lilvPlugin, lilvPort,
                                                  ctx->statics->resize_port_minimum_size_node);
        auto rszMinimumSize = minimumSizeNode ? (size_t) lilv_node_as_int(minimumSizeNode) : 0;
        if (minimumSizeNode)
            ctx->explicit_port_buffer_sizes[i] = rszMinimumSize;

        if (IS_ATOM_PORT(ctx, lilvPlugin, lilvPort)) {
            auto bufferSize = minimumSizeNode ? ctx->explicit_port_buffer_sizes[i]
                                              : ctx->atom_buffer_size;

            // (2) ^
            if (IS_INPUT_PORT(ctx, lilvPlugin, lilvPort)) {
                const bool supportsMidi = lilv_port_supports_event(
                        lilvPlugin, lilvPort, ctx->statics->midi_event_uri_node);
                const bool supportsTime = lilv_port_supports_event(
                        lilvPlugin, lilvPort, ctx->statics->time_position_uri_node);
                if (supportsMidi)
                    ctx->mappings.ump_group_to_atom_in_port[numLV2MidiInPorts++] = i;
                if (supportsTime) {
                    ctx->mappings.lv2_time_input_ports.push_back(i);
                    bufferSize = std::max(bufferSize, static_cast<size_t>(ctx->atom_buffer_size));
                    ctx->explicit_port_buffer_sizes[i] = bufferSize;
                }
                if (supportsMidi || supportsTime) {
                    ctx->atom_inputs[i] = static_cast<LV2_Atom_Sequence *>(calloc(bufferSize, 1));
                    lv2_atom_forge_init(&ctx->atom_forges_in[i], &ctx->features.urid_map_feature_data);
                    ctx->atom_input_frames.try_emplace(i);
                } else {
                    // it may be unused in AAP, but we have to allocate a buffer for such an Atom port anyways.
                    ctx->explicitly_allocated_port_buffers[i] = calloc(bufferSize, 1);
                    if (lilv_port_supports_event(lilvPlugin, lilvPort,
                                                 ctx->statics->patch_message_uri_node))
                        ctx->mappings.lv2_patch_in_port = i;
                }
            } else {
                if (lilv_port_supports_event(lilvPlugin, lilvPort,
                                             ctx->statics->midi_event_uri_node)) {
                    ctx->mappings.atom_out_port_to_ump_group[i] = numLV2MidiOutPorts++;
                    ctx->midi_atom_outputs[i] = static_cast<LV2_Atom_Sequence *>(calloc(
                            bufferSize, 1));
                } else {
                    // it may be unused in AAP, but we have to allocate a buffer for such an Atom port anyways.
                    ctx->explicitly_allocated_port_buffers[i] = calloc(bufferSize, 1);
                    if (lilv_port_supports_event(lilvPlugin, lilvPort,
                                                 ctx->statics->patch_message_uri_node))
                        ctx->mappings.lv2_patch_out_port = i;
                }
            }
        }
        // (1) ^
        else if (rszMinimumSize > buffer->num_frames(buffer) * sizeof(float)) {
            if (ctx->explicitly_allocated_port_buffers[i])
                free(ctx->explicitly_allocated_port_buffers[i]);
            ctx->explicitly_allocated_port_buffers[i] = calloc(rszMinimumSize, 1);
        } else if (IS_CONTROL_PORT(ctx, lilvPlugin, lilvPort)) {
            // (3) ^ (we don't allocate for each ControlPort)
            ctx->mappings.lv2_index_to_port[lilv_port_get_index(lilvPlugin, lilvPort)] = i;
        } else {
            // (4) ^ (CV ports are not mapped)
            auto mapped = lv2AudioToAAP.find((uint32_t) i);
            if (mapped != lv2AudioToAAP.end() && mapped->second >= 0) {
                ctx->mappings.aap_to_lv2_portmap[mapped->second] = i;
                ctx->mappings.lv2_to_aap_portmap[i] = mapped->second;
            }
        }
    }
}

void clearBufferForRun(AAPLV2PluginContext* ctx, aap_buffer_t *buffer) {
    auto lilvPlugin = ctx->plugin;
    auto instance = ctx->instance;
    uint32_t numLV2Ports = lilv_plugin_get_num_ports(lilvPlugin);

    auto uridMap = &ctx->features.urid_map_feature_data;
    for (auto p : ctx->midi_atom_outputs)
        lv2_atom_forge_init(&ctx->midi_forges_out[p.first], uridMap);
    lv2_atom_forge_init(&ctx->patch_forge_in, uridMap);
    lv2_atom_forge_init(&ctx->patch_forge_out, uridMap);

    if (buffer != ctx->cached_buffer) {
        for (int p = 0; p < numLV2Ports; p++) {
            auto epbIter = ctx->explicitly_allocated_port_buffers.find(p);
            if (epbIter != ctx->explicitly_allocated_port_buffers.end()) {
                lilv_instance_connect_port(instance, p, epbIter->second);
                continue;
            }
            auto midiInIter = ctx->atom_inputs.find(p);
            if (midiInIter != ctx->atom_inputs.end()) {
                lilv_instance_connect_port(instance, p, midiInIter->second);
                continue;
            }
            auto midiOutIter = ctx->midi_atom_outputs.find(p);
            if (midiOutIter != ctx->midi_atom_outputs.end()) {
                lilv_instance_connect_port(instance, p, midiOutIter->second);
                continue;
            }

            const LilvPort *lilvPort = lilv_plugin_get_port_by_index(lilvPlugin, p);
            if (IS_CONTROL_PORT(ctx, lilvPlugin, lilvPort)) {
                lilv_instance_connect_port(instance, p, ctx->control_buffer_pointers + p);
                continue;
            }

            // otherwise, it is either an audio port or CV port or whatever.
            int32_t aapPortIndex = ctx->mappings.lv2_to_aap_portmap[p];
            if (aapPortIndex >= 0)
                lilv_instance_connect_port(instance, p, buffer->get_buffer(buffer, aapPortIndex));
            else
                lilv_instance_connect_port(instance, p, IS_INPUT_PORT(ctx, lilvPlugin, lilvPort) ?
                                                        ctx->dummy_input_buffer : ctx->dummy_raw_buffer);
        }
        ctx->cached_buffer = buffer;
    }

    // Clean up Atom output sequences.
    resetEventAtomBuffers(ctx, buffer, ctx->atom_inputs, true);
    resetEventAtomBuffers(ctx, buffer, ctx->midi_atom_outputs, false);
    resetPatchAtomBuffer(ctx, buffer, ctx->mappings.lv2_patch_in_port);
    resetPatchAtomBuffer(ctx, buffer, ctx->mappings.lv2_patch_out_port);
}

void aap_lv2_plugin_prepare(AndroidAudioPlugin *plugin, int32_t sampleRate, aap_buffer_t *buffer) {
    auto ctx = (AAPLV2PluginContext *) plugin->plugin_specific;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_ERROR)
        return;
    // It can be prepared again unless it is active (e.g. after the host changed the buffer size).
    if (ctx->instance_state != AAP_LV2_INSTANCE_STATE_INITIAL && ctx->instance_state != AAP_LV2_INSTANCE_STATE_PREPARED) {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_LV2_TAG, "LV2 plugin %s not at unprepared state.", ctx->aap_plugin_id.c_str());
        ctx->instance_state = AAP_LV2_INSTANCE_STATE_ERROR;
        return;
    }

    // We set this here, but LV2 requires sample rate at instantiation time.
    ctx->sample_rate = sampleRate;

    allocatePortBuffers(plugin, buffer);
    clearBufferForRun(ctx, buffer);

    ctx->instance_state = AAP_LV2_INSTANCE_STATE_PREPARED;

    aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_LV2_TAG, "LV2 plugin %s is ready, prepared.", ctx->aap_plugin_id.c_str());
}

void aap_lv2_plugin_activate(AndroidAudioPlugin *plugin) {
    auto ctx = (AAPLV2PluginContext *) plugin->plugin_specific;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_ERROR)
        return;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_TERMINATING)
        return;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_PREPARED) {
        lilv_instance_activate(ctx->instance);
        ctx->instance_state = AAP_LV2_INSTANCE_STATE_ACTIVE;
    } else {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_LV2_TAG, "LV2 plugin %s is not at prepared state.", ctx->aap_plugin_id.c_str());
        ctx->instance_state = AAP_LV2_INSTANCE_STATE_ERROR;
    }
}

bool readMidi2Parameter(uint8_t *group, uint8_t* channel, uint8_t* key, uint8_t* extra,
                        uint16_t *index, uint32_t *value, cmidi2_ump* ump) {
    auto raw = (uint32_t*) ump;
    return aapReadMidi2ParameterSysex8(group, channel, key, extra, index, value,
                                       *raw, *(raw + 1), *(raw + 2), *(raw + 3));
}

static void writeTimePosition(AAPLV2PluginContext* ctx, const cmidi2_ump* ump, int64_t frameTime) {
    if (ctx->mappings.lv2_time_input_ports.empty() ||
        cmidi2_ump_get_status_byte(ump) != 0x10 || // Complete Flex Data packet addressed to the group.
        cmidi2_ump_get_byte_at(ump, 2) != CMIDI2_FLEX_DATA_BANK_SETUP_AND_PERFORMANCE)
        return;

    switch (cmidi2_ump_get_byte_at(ump, 3)) {
        case CMIDI2_FLEX_DATA_STATUS_SET_TEMPO: {
            const auto duration = cmidi2_ump_get_32_to_64(ump); // 10 ns per quarter note.
            if (duration == 0)
                return;
            ctx->host_tempo = static_cast<float>(6'000'000'000.0 / duration);
            break;
        }
        case CMIDI2_FLEX_DATA_STATUS_SET_TIME_SIGNATURE: {
            const auto numerator = cmidi2_ump_get_byte_at(ump, 4);
            const auto denominatorPower = cmidi2_ump_get_byte_at(ump, 5);
            if (numerator == 0 || denominatorPower >= std::numeric_limits<int32_t>::digits)
                return;
            ctx->host_meter_numerator = numerator;
            ctx->host_meter_denominator = int32_t{1} << denominatorPower;
            break;
        }
        default:
            return;
    }

    // Include all known values so a plugin can replace its entire position on each update.
    const bool hasTimeSignature = ctx->host_meter_denominator != 0;
    const auto propertyCount = (ctx->host_tempo ? 1u : 0u) + (hasTimeSignature ? 2u : 0u);
    const auto propertySize = sizeof(LV2_Atom_Property_Body) + lv2_atom_pad_size(sizeof(uint32_t));
    const auto eventSize = sizeof(int64_t) + sizeof(LV2_Atom_Object) + propertyCount * propertySize;
    for (auto port : ctx->mappings.lv2_time_input_ports) {
        auto& forge = ctx->atom_forges_in[port];
        if (!forge.stack || eventSize > forge.size - forge.offset)
            continue;

        LV2_Atom_Forge_Frame object;
        lv2_atom_forge_frame_time(&forge, frameTime);
        lv2_atom_forge_object(&forge, &object, 0, ctx->urids.urid_time_position);
        if (ctx->host_tempo) {
            lv2_atom_forge_key(&forge, ctx->urids.urid_time_beats_per_minute);
            lv2_atom_forge_float(&forge, *ctx->host_tempo);
        }
        if (hasTimeSignature) {
            lv2_atom_forge_key(&forge, ctx->urids.urid_time_beats_per_bar);
            lv2_atom_forge_float(&forge, static_cast<float>(ctx->host_meter_numerator));
            lv2_atom_forge_key(&forge, ctx->urids.urid_time_beat_unit);
            lv2_atom_forge_int(&forge, ctx->host_meter_denominator);
        }
        lv2_atom_forge_pop(&forge, &object);
    }
}

// Only events in [chunkStart, chunkStart + chunkLength) of the whole frameCount block are written, relative to chunkStart.
bool
write_midi2_events_as_midi1_to_lv2_forge(AAPLV2PluginContext* ctx, aap_buffer_t *buffer, int32_t frameCount,
                                         int32_t chunkStart, int32_t chunkLength) {

    const int32_t aapInPort = ctx->mappings.aap_midi_in_port;
    void *src = aapInPort >= 0 ? buffer->get_buffer(buffer, aapInPort) : nullptr;

    if (aapInPort >= 0 && src == nullptr) {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_LV2_TAG, "AAP input port %d is not assigned a valid buffer.", aapInPort);
        return false;
    }

    for (auto& [port, forge] : ctx->atom_forges_in)
        lv2_atom_forge_sequence_head(&forge, &ctx->atom_input_frames[port], ctx->urids.urid_time_frame);

    const auto capacity = src ? buffer->get_buffer_size(buffer, aapInPort) : 0;
    auto* header = static_cast<AAPMidiBufferHeader*>(src);
    auto* umpStart = header ? reinterpret_cast<cmidi2_ump*>(header + 1) : nullptr;
    const auto wordCount = capacity >= static_cast<int32_t>(sizeof(AAPMidiBufferHeader))
            ? std::min<size_t>(header->length, capacity - sizeof(AAPMidiBufferHeader)) / sizeof(cmidi2_ump)
            : 0;
    uint64_t currentJRTimestamp = 0; // unit of 1/31250 sec. (JR_TIMESTAMP_TICKS_PER_SECOND)

    uint8_t midi1Bytes[16];

    // We deal with both MIDI and Patch (parameter changes) from the unified UMP sequence, while
    // this function has to deal with multiple use-cases, in particular:
    // - The Patch Atom sequence and the MIDI Atom sequence might be the only one, then
    //   they have to be unified, ordered by the event timestamp.
    // - The Patch Atom sequence and the MIDI Atom sequence might be different, then
    //   we have to store them separately.
    // - There may not be a Patch Atom sequence, then it may be ControlPort.
    //   In that case, there may be no Atom output.
    // - There may be no Atom sequence at all, when it is an effect plugin and has only ControlPorts.
    // - There may be more than one MIDI Atom sequences. We differentiate the destination
    //   (input to LV2) by UMP "group".

    int32_t prevGroup{-1};
    int32_t atomMidiIn{-1};
    LV2_Atom_Forge *midiForge{nullptr};
    auto& portmap = ctx->mappings.ump_group_to_atom_in_port;

    for (size_t offset = 0; offset < wordCount;) {
        auto* ump = umpStart + offset;
        const auto packetWords = cmidi2_ump_get_message_size_bytes(ump) / sizeof(cmidi2_ump);
        if (packetWords > wordCount - offset)
            break;
        offset += packetWords;

        auto targetUmpGroup = cmidi2_ump_get_group(ump);
        if (prevGroup != targetUmpGroup) {
            prevGroup = targetUmpGroup;
            atomMidiIn = portmap.find(targetUmpGroup) == portmap.end() ?
                    -1 : ctx->mappings.ump_group_to_atom_in_port[targetUmpGroup];
            midiForge = atomMidiIn < 0 ? nullptr : &ctx->atom_forges_in[atomMidiIn];
        }

        auto messageType = cmidi2_ump_get_message_type(ump);
        auto statusCode = cmidi2_ump_get_status_code(ump); // may not apply, but won't break.

        // update time info if it is a utility message, and skip Atom event emission.
        if (messageType == CMIDI2_MESSAGE_TYPE_UTILITY) {
            switch (statusCode) {
            case CMIDI2_UTILITY_STATUS_JR_CLOCK:
                // FIXME: take JR_CLOCK into consideration
                break;
            case CMIDI2_UTILITY_STATUS_JR_TIMESTAMP:
                currentJRTimestamp += cmidi2_ump_get_jr_timestamp_timestamp(ump);
                break;
            }
            continue;
        }

        auto frameTime = static_cast<int64_t>(
                (double) currentJRTimestamp / CMIDI2_JR_TIMESTAMP_TICKS_PER_SECOND * ctx->sample_rate);
        if (frameCount > 0 && frameTime >= frameCount)
            frameTime = frameCount - 1;
        if (frameTime < chunkStart || (frameTime >= chunkStart + chunkLength && chunkStart + chunkLength < frameCount))
            continue;
        frameTime -= chunkStart;

        if (messageType == CMIDI2_MESSAGE_TYPE_FLEX_DATA) {
            writeTimePosition(ctx, ump, frameTime);
            continue;
        }

        uint8_t paramGroup, paramChannel, paramKey{0}, paramExtra{0};
        uint16_t paramId;
        uint32_t paramValue;

        if (messageType == CMIDI2_MESSAGE_TYPE_SYSEX8_MDS &&
            readMidi2Parameter(&paramGroup, &paramChannel, &paramKey, &paramExtra, &paramId, &paramValue, ump)) {
            // Parameter changes.
            // They are used either for Atom Sequence or ControlPort.
            auto minValue = ctx->getAAPParameterProperty(paramId, AAP_PARAMETER_PROPERTY_MIN_VALUE);
            auto maxValue = ctx->getAAPParameterProperty(paramId, AAP_PARAMETER_PROPERTY_MAX_VALUE);
            float paramValueF32 = (float) aapParameterTransportUint32ToPlain(minValue, maxValue, paramValue);
            // FIXME: there should be some normative way to identify whether we should use LV2 patch or ControlPort...
            if (ctx->mappings.lv2_patch_in_port >= 0 &&
                !ctx->mappings.lv2_index_to_port.contains(paramId)) {
                // write Patch to the Atom port
                auto patchForge = &ctx->patch_forge_in;

                /*
                LV2_Atom_Forge_Frame patchFrame;
                lv2_atom_forge_object(patchForge, &patchFrame, 0, ctx->urids.urid_patch_set);
                lv2_atom_forge_key(patchForge, ctx->urids.urid_patch_property);
                 */

                // FIXME: implement patch object output
                //assert(false);

                void* ptr = ctx->explicitly_allocated_port_buffers[ctx->mappings.lv2_patch_in_port];
                ((LV2_Atom_Sequence*) ptr)->atom.size = patchForge->offset - sizeof(LV2_Atom);
            } else {
                // set ControlPort value.
                uint32_t portIndex = ctx->mappings.lv2_index_to_port[paramId];
                if ((int32_t) portIndex != ctx->free_wheeling_port)
                    ctx->control_buffer_pointers[portIndex] = paramValueF32;
            }

            continue;
        }

        // Otherwise - MIDI message. Downconvert from UMP to bytestream using the same helper path
        // that AAPInstrumentSample relies on.
        auto midiEventSize = cmidi2_convert_single_ump_to_midi1(midi1Bytes, sizeof(midi1Bytes), ump);
        if (midiEventSize <= 0)
            continue;

        if (!midiForge || !midiForge->stack)
            continue;

        const auto eventSize = sizeof(LV2_Atom_Event) + lv2_atom_pad_size(midiEventSize);
        if (eventSize > midiForge->size - midiForge->offset)
            continue;

        lv2_atom_forge_frame_time(midiForge, frameTime);
        lv2_atom_forge_atom(midiForge, midiEventSize, ctx->urids.urid_midi_event_type);
        lv2_atom_forge_write(midiForge, midi1Bytes, midiEventSize);
    }

    for (auto& [port, forge] : ctx->atom_forges_in)
        lv2_atom_forge_pop(&forge, &ctx->atom_input_frames[port]);

    return true;
}

bool
read_forge_events_as_midi2_events(AAPLV2PluginContext* ctx, aap_buffer_t * buffer) {
    int32_t aapOutPort = ctx->mappings.aap_midi_out_port;
    if (aapOutPort < 0)
        return true;

    auto* header = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, aapOutPort));
    if (!header)
        return false;

    header->length = 0;
    auto outputCapacity = buffer->get_buffer_size(buffer, aapOutPort);
    if (outputCapacity <= static_cast<int32_t>(sizeof(AAPMidiBufferHeader)))
        return true;

    auto* outputBytes = reinterpret_cast<uint8_t*>(header) + sizeof(AAPMidiBufferHeader);
    auto remainingCapacity = static_cast<size_t>(outputCapacity - sizeof(AAPMidiBufferHeader));
    size_t written = 0;

    auto writeParameter = [&](int32_t parameterId, double minValue, double maxValue, double value) {
        if (written + 16 > remainingCapacity)
            return false;
        auto* message = reinterpret_cast<uint32_t*>(outputBytes + written);
        aapMidi2ParameterSysex8(message, message + 1, message + 2, message + 3,
                                0, 0, 0, 0,
                                static_cast<uint16_t>(parameterId),
                                aapParameterPlainToTransportUint32(minValue, maxValue, value));
        written += 16;
        return true;
    };

    for (auto* parameter : ctx->aapParams) {
        auto parameterId = parameter->stable_id;
        if (parameterId < 0)
            continue;
        if (parameterId >= static_cast<int32_t>(ctx->last_emitted_parameter_values.size()))
            continue;

        auto currentValue = ctx->control_buffer_pointers[parameterId];
        auto previousValue = ctx->last_emitted_parameter_values[parameterId];
        if (!ctx->emit_all_parameter_values && currentValue == previousValue)
            continue;
        if (!writeParameter(parameterId, parameter->min_value, parameter->max_value, currentValue))
            break;
        ctx->last_emitted_parameter_values[parameterId] = currentValue;
    }

    header->length = static_cast<uint32_t>(written);
    ctx->emit_all_parameter_values = false;

    return true;
}

void connectMappedAudioPorts(AAPLV2PluginContext* ctx, aap_buffer_t *buffer, int32_t frameOffset) {
    for (auto& [aapPort, lv2Port] : ctx->mappings.aap_to_lv2_portmap)
        lilv_instance_connect_port(ctx->instance, lv2Port, static_cast<float*>(buffer->get_buffer(buffer, aapPort)) + frameOffset);
}

const char *AAP_LV2_TRACE_SECTION_NAME = "aap::lv2::process";
const char *AAP_LV2_TRACE_SECTION_RUN_NAME = "aap::lv2::lilv_run";

void aap_lv2_plugin_process(AndroidAudioPlugin *plugin,
                            aap_buffer_t *buffer,
                            int32_t frameCount,
                            int64_t timeoutInNanoseconds) {
    // FIXME: use timeoutInNanoseconds?

    auto ctx = (AAPLV2PluginContext *) plugin->plugin_specific;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_ERROR)
        return;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_TERMINATING)
        return;
    if (ctx->instance_state != AAP_LV2_INSTANCE_STATE_ACTIVE) {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_LV2_TAG, "LV2 plugin %s is not at prepared state.", ctx->aap_plugin_id.c_str());
        ctx->instance_state = AAP_LV2_INSTANCE_STATE_ERROR;
        return;
    }

    struct timespec tsBegin{0, 0}, tsEnd{0, 0};
    struct timespec tsRunBegin{0, 0}, tsRunEnd{0, 0};
#if ANDROID
    if (ATrace_isEnabled()) {
        ATrace_beginSection(AAP_LV2_TRACE_SECTION_NAME);
        clock_gettime(CLOCK_REALTIME, &tsBegin);
    }
#endif

    // pre-process

    clearBufferForRun(ctx, buffer);

    auto numFramesInBuffer = buffer->num_frames(buffer);
    if (numFramesInBuffer < frameCount) {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_LV2_TAG, "frameCount passed to process() function is larger than num_frames() in aap_buffer_t.");
        frameCount = numFramesInBuffer;
    }

    // process
#if ANDROID
    if (ATrace_isEnabled()) {
        ATrace_beginSection(AAP_LV2_TRACE_SECTION_RUN_NAME);
        clock_gettime(CLOCK_REALTIME, &tsRunBegin);
    }
#endif

    // A block longer than the promised maxBlockLength runs in equal chunks, so none falls below minBlockLength.
    const int32_t maxChunk = ctx->features.maxBlockLengthValue;
    const int32_t numChunks = std::max(1, (frameCount + maxChunk - 1) / maxChunk);
    int32_t chunkStart = 0;
    for (int32_t chunk = 0; chunk < numChunks; chunk++) {
        auto remainingChunks = numChunks - chunk;
        auto chunkLength = (frameCount - chunkStart + remainingChunks - 1) / remainingChunks;
        if (chunk > 0) {
            resetEventAtomBuffers(ctx, buffer, ctx->atom_inputs, true);
            resetEventAtomBuffers(ctx, buffer, ctx->midi_atom_outputs, false);
            resetPatchAtomBuffer(ctx, buffer, ctx->mappings.lv2_patch_in_port);
            resetPatchAtomBuffer(ctx, buffer, ctx->mappings.lv2_patch_out_port);
            connectMappedAudioPorts(ctx, buffer, chunkStart);
        }

        // Offline, wait for what was requested in realtime mode, so that its result is not missed.
        if (ctx->offline_mode)
            while (ctx->worker_requests_pending.load(std::memory_order_acquire) > 0)
                usleep(100);

        /* Process any worker replies. */
        jalv_worker_emit_responses(&ctx->state_worker, ctx->instance);
        jalv_worker_emit_responses(&ctx->worker, ctx->instance);

        /* Notify the plugin the run() cycle is finished */
        if (ctx->worker.iface && ctx->worker.iface->end_run)
            ctx->worker.iface->end_run(ctx->instance->lv2_handle);

        // Convert AAP MIDI/MIDI2 messages into Atom Sequence of MidiEvent.
        // Here, we iterate over UMPs multiple times, which would look inefficient, but in practice
        // there would be only one MIDI port, and there would not be many MIDI in messages.
        if (!write_midi2_events_as_midi1_to_lv2_forge(ctx, buffer, frameCount, chunkStart, chunkLength))
            break;

        lilv_instance_run(ctx->instance, chunkLength);
        chunkStart += chunkLength;
    }
    if (numChunks > 1)
        connectMappedAudioPorts(ctx, buffer, 0);

#if ANDROID
    if (ATrace_isEnabled()) {
        clock_gettime(CLOCK_REALTIME, &tsRunEnd);
        ATrace_setCounter(AAP_LV2_TRACE_SECTION_RUN_NAME,
                          (tsRunEnd.tv_sec - tsRunBegin.tv_sec) * 1000000000 + tsRunEnd.tv_nsec - tsRunBegin.tv_nsec);
        ATrace_endSection();
    }
#endif

    // post-process

    read_forge_events_as_midi2_events(ctx, buffer);
    ctx->detectLatencyChange();

#if ANDROID
    if (ATrace_isEnabled()) {
        clock_gettime(CLOCK_REALTIME, &tsEnd);
        ATrace_setCounter(AAP_LV2_TRACE_SECTION_NAME,
                          (tsEnd.tv_sec - tsBegin.tv_sec) * 1000000000 + tsEnd.tv_nsec - tsBegin.tv_nsec);
        ATrace_endSection();
    }
#endif
}

void aap_lv2_plugin_deactivate(AndroidAudioPlugin *plugin) {
    auto ctx = (AAPLV2PluginContext *) plugin->plugin_specific;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_ERROR)
        return;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_TERMINATING)
        return;
    if (ctx->instance_state == AAP_LV2_INSTANCE_STATE_ACTIVE) {
        lilv_instance_deactivate(ctx->instance);
        ctx->cached_buffer = nullptr;
        ctx->instance_state = AAP_LV2_INSTANCE_STATE_PREPARED;
    } else {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_LV2_TAG, "LV2 plugin %s is not at prepared state.",
                     ctx->aap_plugin_id.c_str());
        ctx->instance_state = AAP_LV2_INSTANCE_STATE_ERROR;
    }
}

AndroidAudioPlugin *aap_lv2_plugin_new(
        AndroidAudioPluginFactory *pluginFactory,
        const char *pluginUniqueID,
        AndroidAudioPluginHost *host);

void aap_lv2_plugin_delete(
        AndroidAudioPluginFactory *,
        AndroidAudioPlugin *plugin);

// FIXME: restructure AAPLV2Context and make it ordinal source code structure.
#include "aap-lv2-extensions.cpp"

AndroidAudioPluginFactory aap_lv2_factory{aap_lv2_plugin_new,
                                          aap_lv2_plugin_delete,
                                          nullptr};

} // namespace aaplv2bridge

extern "C" {

AndroidAudioPluginFactory *GetAndroidAudioPluginFactoryLV2Bridge() { return &aaplv2bridge::aap_lv2_factory; }

} // extern "C"
