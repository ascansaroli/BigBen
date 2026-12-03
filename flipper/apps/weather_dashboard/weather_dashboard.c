/*
 * Weather Dashboard - a passive Sub-GHz weather-sensor viewer for Flipper Zero.
 *
 * It ONLY receives. It never transmits. It listens on the common weather-sensor
 * frequencies (433.92 MHz by default, 315 MHz selectable), decodes unencrypted
 * sensor broadcasts that are already filling the air, and shows the latest
 * temperature / humidity / channel / battery on screen.
 *
 * Receiving public unencrypted broadcasts like this is legal in most places.
 * There is deliberately no transmit path in this app.
 */

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <locale/locale.h>

#include <lib/subghz/subghz_worker.h>
#include <lib/subghz/receiver.h>
#include <lib/subghz/environment.h>
#include <lib/subghz/protocols/protocol_items.h>
#include <lib/subghz/devices/devices.h>
#include <lib/subghz/devices/cc1101_int/cc1101_int_interconnect.h>

#include <flipper_format/flipper_format.h>
#include <flipper_format/flipper_format_i.h>

#define TAG "WeatherDashboard"

// Frequencies we cycle through with the Left/Right keys.
static const uint32_t kFrequencies[] = {433920000, 315000000, 868350000};
static const size_t kFrequencyCount = sizeof(kFrequencies) / sizeof(kFrequencies[0]);

typedef struct {
    bool valid;
    FuriString* protocol; // e.g. "Nexus-TH", "Acurite-606TX"
    float temp_c; // temperature in Celsius
    bool has_temp;
    uint8_t humidity; // %
    bool has_humidity;
    uint8_t channel;
    bool has_channel;
    uint8_t battery; // 1 = ok, 0 = low (sensor-dependent)
    bool has_battery;
    uint32_t id; // sensor id
    bool has_id;
    uint32_t last_seen_tick; // furi_get_tick() at last decode
    uint32_t count; // total frames decoded this session
} WeatherReading;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* input_queue;

    SubGhzWorker* worker;
    SubGhzReceiver* receiver;
    SubGhzEnvironment* environment;
    const SubGhzDevice* device;

    FuriMutex* mutex; // guards `reading`
    WeatherReading reading;

    size_t freq_index;
    bool running; // radio currently receiving
    volatile bool quit;
} WeatherApp;

// ---- Helpers to pull fields out of a decoded protocol frame --------------

// A decoded frame is serialized by the firmware into a FlipperFormat key/value
// blob. Different sensor protocols expose different keys, so we read whatever
// is present rather than assuming one layout.
static bool ff_read_u32(FlipperFormat* ff, const char* key, uint32_t* out) {
    flipper_format_rewind(ff);
    return flipper_format_read_uint32(ff, key, out, 1);
}

static bool ff_read_i32(FlipperFormat* ff, const char* key, int32_t* out) {
    flipper_format_rewind(ff);
    return flipper_format_read_int32(ff, key, out, 1);
}

static bool ff_read_float(FlipperFormat* ff, const char* key, float* out) {
    flipper_format_rewind(ff);
    return flipper_format_read_float(ff, key, out, 1);
}

static void weather_apply_frame(WeatherApp* app, FuriString* protocol, FlipperFormat* ff) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    WeatherReading* r = &app->reading;

    r->valid = true;
    r->count++;
    r->last_seen_tick = furi_get_tick();
    furi_string_set(r->protocol, protocol);

    // Temperature: weather protocols usually store it as a float "Temp" (C),
    // sometimes as an int tenths-of-degree "Temp10". Try both.
    float tf = 0;
    int32_t ti = 0;
    if(ff_read_float(ff, "Temp", &tf)) {
        r->temp_c = tf;
        r->has_temp = true;
    } else if(ff_read_i32(ff, "Temp", &ti)) {
        r->temp_c = (float)ti;
        r->has_temp = true;
    } else {
        r->has_temp = false;
    }

    uint32_t u = 0;
    r->has_humidity = ff_read_u32(ff, "Hum", &u);
    if(r->has_humidity) r->humidity = (uint8_t)u;

    r->has_channel = ff_read_u32(ff, "Channel", &u);
    if(r->has_channel) r->channel = (uint8_t)u;

    r->has_battery = ff_read_u32(ff, "Batt", &u) || ff_read_u32(ff, "Battery", &u);
    if(r->has_battery) r->battery = (uint8_t)u;

    r->has_id = ff_read_u32(ff, "Id", &u) || ff_read_u32(ff, "Sensor", &u);
    if(r->has_id) r->id = u;

    furi_mutex_release(app->mutex);
}

// Called by the receiver whenever a protocol successfully decodes a frame.
static void weather_rx_callback(SubGhzReceiver* receiver, SubGhzProtocolDecoderBase* decoder, void* context) {
    WeatherApp* app = context;

    FuriString* protocol = furi_string_alloc();
    furi_string_set(protocol, decoder->protocol->name);

    // Serialize the decoded frame to a FlipperFormat blob and read fields.
    FlipperFormat* ff = flipper_format_string_alloc();
    SubGhzProtocolStatus status = subghz_protocol_decoder_base_serialize(decoder, ff, NULL);
    if(status == SubGhzProtocolStatusOk) {
        weather_apply_frame(app, protocol, ff);
        if(app->view_port) view_port_update(app->view_port);
    }
    flipper_format_free(ff);
    furi_string_free(protocol);

    subghz_receiver_reset(receiver);
}

// ---- Radio start/stop ----------------------------------------------------

static void weather_radio_start(WeatherApp* app) {
    if(app->running) return;
    uint32_t freq = kFrequencies[app->freq_index];

    if(!subghz_devices_is_frequency_valid(app->device, freq)) {
        FURI_LOG_W(TAG, "Frequency %lu not valid on this device", freq);
        return;
    }

    subghz_devices_reset(app->device);
    subghz_devices_idle(app->device);
    subghz_devices_load_preset(app->device, FuriHalSubGhzPresetOok650Async, NULL);
    freq = subghz_devices_set_frequency(app->device, freq);

    subghz_worker_start(app->worker);
    subghz_devices_start_async_rx(app->device, subghz_worker_rx_callback, app->worker);
    app->running = true;
    FURI_LOG_I(TAG, "RX started on %lu", freq);
}

static void weather_radio_stop(WeatherApp* app) {
    if(!app->running) return;
    subghz_devices_stop_async_rx(app->device);
    subghz_worker_stop(app->worker);
    subghz_devices_idle(app->device);
    app->running = false;
    FURI_LOG_I(TAG, "RX stopped");
}

// ---- UI ------------------------------------------------------------------

static void weather_draw_callback(Canvas* canvas, void* context) {
    WeatherApp* app = context;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    WeatherReading r = app->reading; // shallow copy of scalars
    FuriString* proto = furi_string_alloc_set(app->reading.protocol);
    uint32_t freq = kFrequencies[app->freq_index];
    bool running = app->running;
    furi_mutex_release(app->mutex);

    canvas_clear(canvas);

    // Header: frequency + RX state
    canvas_set_font(canvas, FontPrimary);
    char hdr[32];
    snprintf(hdr, sizeof(hdr), "%lu.%02lu MHz", freq / 1000000, (freq % 1000000) / 10000);
    canvas_draw_str(canvas, 2, 10, hdr);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 126, 10, AlignRight, AlignBottom, running ? "RX" : "off");
    canvas_draw_line(canvas, 0, 12, 128, 12);

    if(!r.valid) {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 28, "Listening for sensors...");
        canvas_draw_str(canvas, 2, 40, "Left/Right: change freq");
        canvas_draw_str(canvas, 2, 50, "OK: pause   Back: exit");
        furi_string_free(proto);
        return;
    }

    // Big temperature line
    canvas_set_font(canvas, FontBigNumbers);
    char big[16];
    if(r.has_temp) {
        snprintf(big, sizeof(big), "%d.%01dC", (int)r.temp_c, abs((int)(r.temp_c * 10) % 10));
    } else {
        snprintf(big, sizeof(big), "--.-");
    }
    canvas_draw_str(canvas, 2, 36, big);

    // Humidity top-right
    canvas_set_font(canvas, FontSecondary);
    if(r.has_humidity) {
        char h[16];
        snprintf(h, sizeof(h), "%u%% RH", r.humidity);
        canvas_draw_str_aligned(canvas, 126, 30, AlignRight, AlignBottom, h);
    }

    // Protocol + id + channel + battery line
    char line[48];
    snprintf(line, sizeof(line), "%s", furi_string_get_cstr(proto));
    canvas_draw_str(canvas, 2, 48, line);

    char meta[48];
    size_t n = 0;
    meta[0] = '\0';
    if(r.has_channel) n += snprintf(meta + n, sizeof(meta) - n, "ch%u ", r.channel);
    if(r.has_id) n += snprintf(meta + n, sizeof(meta) - n, "id%lu ", r.id);
    if(r.has_battery) n += snprintf(meta + n, sizeof(meta) - n, "%s", r.battery ? "batt ok" : "batt LOW");
    canvas_draw_str(canvas, 2, 58, meta);

    // Frames counter bottom-right
    char cnt[16];
    snprintf(cnt, sizeof(cnt), "#%lu", r.count);
    canvas_draw_str_aligned(canvas, 126, 58, AlignRight, AlignBottom, cnt);

    furi_string_free(proto);
}

static void weather_input_callback(InputEvent* event, void* context) {
    WeatherApp* app = context;
    furi_message_queue_put(app->input_queue, event, FuriWaitForever);
}

// ---- Lifecycle -----------------------------------------------------------

static WeatherApp* weather_app_alloc(void) {
    WeatherApp* app = malloc(sizeof(WeatherApp));
    memset(app, 0, sizeof(WeatherApp));

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->reading.protocol = furi_string_alloc();
    app->freq_index = 0;

    // Sub-GHz plumbing: environment holds the protocol registry, the receiver
    // runs the decoders, the worker feeds raw radio data into the receiver.
    app->environment = subghz_environment_alloc();
    subghz_environment_set_protocol_registry(
        app->environment, (void*)&subghz_protocol_registry);

    app->receiver = subghz_receiver_alloc_init(app->environment);
    subghz_receiver_set_filter(app->receiver, SubGhzProtocolFlag_Decodable);
    subghz_receiver_set_rx_callback(app->receiver, weather_rx_callback, app);

    app->worker = subghz_worker_alloc();
    subghz_worker_set_overrun_callback(
        app->worker, (SubGhzWorkerOverrunCallback)subghz_receiver_reset);
    subghz_worker_set_pair_callback(
        app->worker, (SubGhzWorkerPairCallback)subghz_receiver_decode);
    subghz_worker_set_context(app->worker, app->receiver);

    // Use the built-in CC1101 radio.
    subghz_devices_init();
    app->device = subghz_devices_get_by_name(SUBGHZ_DEVICE_CC1101_INT_NAME);

    app->input_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, weather_draw_callback, app);
    view_port_input_callback_set(app->view_port, weather_input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    return app;
}

static void weather_app_free(WeatherApp* app) {
    weather_radio_stop(app);

    gui_remove_view_port(app->gui, app->view_port);
    furi_record_close(RECORD_GUI);
    view_port_free(app->view_port);
    furi_message_queue_free(app->input_queue);

    subghz_devices_deinit();
    subghz_worker_free(app->worker);
    subghz_receiver_free(app->receiver);
    subghz_environment_free(app->environment);

    furi_string_free(app->reading.protocol);
    furi_mutex_free(app->mutex);
    free(app);
}

int32_t weather_dashboard_app(void* p) {
    UNUSED(p);
    WeatherApp* app = weather_app_alloc();

    weather_radio_start(app);

    InputEvent event;
    while(!app->quit) {
        if(furi_message_queue_get(app->input_queue, &event, 100) != FuriStatusOk) {
            continue;
        }
        if(event.type != InputTypeShort) continue;

        switch(event.key) {
        case InputKeyBack:
            app->quit = true;
            break;
        case InputKeyOk:
            // Toggle receiving on/off.
            if(app->running)
                weather_radio_stop(app);
            else
                weather_radio_start(app);
            view_port_update(app->view_port);
            break;
        case InputKeyLeft:
            weather_radio_stop(app);
            app->freq_index = (app->freq_index + kFrequencyCount - 1) % kFrequencyCount;
            weather_radio_start(app);
            view_port_update(app->view_port);
            break;
        case InputKeyRight:
            weather_radio_stop(app);
            app->freq_index = (app->freq_index + 1) % kFrequencyCount;
            weather_radio_start(app);
            view_port_update(app->view_port);
            break;
        default:
            break;
        }
    }

    weather_app_free(app);
    return 0;
}
