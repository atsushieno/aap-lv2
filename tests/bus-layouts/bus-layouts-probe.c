#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "lv2/core/lv2.h"

#define MAX_PLUGINS 32
#define MAX_PORTS 32

typedef struct {
    float* ports[MAX_PORTS];
    uint32_t num_ports;
} Probe;

static LV2_Handle instantiate(const LV2_Descriptor* d, double rate, const char* path, const LV2_Feature* const* features) {
    return calloc(1, sizeof(Probe));
}

static void connect_port(LV2_Handle h, uint32_t port, void* data) {
    Probe* self = (Probe*) h;
    self->ports[port] = (float*) data;
    if (port >= self->num_ports) self->num_ports = port + 1;
}

static void run(LV2_Handle h, uint32_t frames) {
    Probe* self = (Probe*) h;
    uint32_t channels = self->num_ports / 2;
    for (uint32_t port = 0; port < channels; port++)
        for (uint32_t i = 0; i < frames; i++)
            self->ports[channels + port][i] = self->ports[port][i] * 100 + port;
}

static void cleanup(LV2_Handle h) { free(h); }

LV2_SYMBOL_EXPORT const LV2_Descriptor* lv2_descriptor(uint32_t index) {
    static char uris[MAX_PLUGINS][64];
    static LV2_Descriptor descriptors[MAX_PLUGINS];
    if (index >= MAX_PLUGINS) return NULL;
    snprintf(uris[index], sizeof(uris[index]), "urn:aap-test:bus-layouts-%u", index);
    descriptors[index] = (LV2_Descriptor) {uris[index], instantiate, connect_port, NULL, run, NULL, cleanup, NULL};
    return &descriptors[index];
}
