/* Remote Master: custom D-pad dashboard and infrared library browser. */
#include <furi.h>
#include <furi_hal.h>
#include <string.h>
#include <stdlib.h>
#include <gui/gui.h>
#include <gui/view.h>
#include <gui/view_dispatcher.h>
#include <gui/modules/text_input.h>
#include <notification/notification.h>
#include <notification/notification_messages.h>
#include <dialogs/dialogs.h>
#include <storage/storage.h>
#include <flipper_format/flipper_format.h>
#include <infrared.h>
#include <infrared_transmit.h>
#include <infrared_worker.h>

#define IR_DIR EXT_PATH("infrared")
#define VIEW_MAIN 0
#define VIEW_TEXT_INPUT 1
#define MAX_SIGNALS 2048
#define MAX_TIMINGS 1024
#define SIGNALS_PER_PAGE 4

typedef enum { ScreenHome, ScreenSignals, ScreenManage, ScreenLearn, ScreenCaptured, ScreenTextInput, ScreenConfirmRemove, ScreenConfirmDeleteRemote, ScreenDpadAssign, ScreenDpadChoose, ScreenMoveButton, ScreenRemotePicker } RemoteScreen;
typedef enum { TextStageDevice, TextStageButton, TextStageRenameDevice, TextStageRenameButton } TextStage;

typedef struct {
    bool is_raw;
    InfraredProtocol protocol;
    uint8_t address[4];
    uint8_t command[4];
    uint8_t address_len;
    uint8_t command_len;
    uint32_t frequency;
    float duty_cycle;
    uint32_t* timings;
    size_t timings_size;
} ParsedSignal;

typedef struct RemoteMaster RemoteMaster;
struct RemoteMaster {
    Gui* gui;
    DialogsApp* dialogs;
    Storage* storage;
    ViewDispatcher* dispatcher;
    View* view;
    TextInput* text_input;
    NotificationApp* notification;
    TextStage text_stage;
    RemoteScreen text_return_screen;
    char device_name[32];
    char button_name[32];
    char device_path[128];
    char rename_old_path[128];
    bool remote_file_created;
    size_t buttons_saved;
    FuriString* selected_file;
    FuriString** signal_names;
    size_t signal_count;
    FuriString** remote_files;
    size_t remote_count;
    size_t remote_selected;
    size_t remote_scroll;
    size_t selected_item;
    size_t manage_selected;
    size_t manage_scroll;
    size_t layout_scroll;
    uint32_t dpad_slots[5];
    uint8_t button_x[MAX_SIGNALS];
    uint16_t button_y[MAX_SIGNALS];
    bool button_hidden[MAX_SIGNALS];
    size_t dpad_selected;
    size_t move_source;
    size_t move_target;
    bool dpad_focus;
    RemoteScreen screen;
    InfraredWorker* worker;
    bool captured;
    bool captured_raw;
    bool captured_duplicate;
    InfraredMessage captured_message;
    uint32_t* captured_timings;
    size_t captured_timings_size;
};

typedef struct {
    RemoteMaster* app;
} RemoteViewModel;

static void refresh_view(RemoteMaster* app);
static void show_home(RemoteMaster* app);
static bool rename_signal_button(RemoteMaster* app, size_t index, const char* new_name);
static bool remove_signal_button(RemoteMaster* app, size_t index);
static bool save_dpad_layout(RemoteMaster* app);
static void load_dpad_layout(RemoteMaster* app);
static void learn_start(RemoteMaster* app);
static void show_message(RemoteMaster* app, const char* title, const char* body);
static bool scan_signal_names(RemoteMaster* app);
static bool parse_signal(RemoteMaster* app, size_t index, ParsedSignal* signal);
static void clear_signal_names(RemoteMaster* app);
static void clear_remote_files(RemoteMaster* app);
static bool scan_remote_files(RemoteMaster* app);
static void open_selected_remote(RemoteMaster* app);
static void keep_selected_visible(RemoteMaster* app);
static uint32_t bytes_to_u32_le(const uint8_t* bytes, uint8_t length);

#define EVENT_SIGNAL_CAPTURED 1
#define LEARNED_IR_PATH EXT_PATH("infrared/RemoteMaster_Learned.ir")

static void infrared_received(void* context, InfraredWorkerSignal* received) {
    RemoteMaster* app = context;
    if(app->captured) return;
    if(infrared_worker_signal_is_decoded(received)) {
        const InfraredMessage* message = infrared_worker_get_decoded_signal(received);
        if(message) {
            app->captured_message = *message;
            app->captured_raw = false;
            app->captured = true;
        }
    } else {
        const uint32_t* timings = NULL;
        size_t count = 0;
        infrared_worker_get_raw_signal(received, &timings, &count);
        if(timings && count && count <= MAX_TIMINGS) {
            app->captured_timings = malloc(sizeof(uint32_t) * count);
            if(app->captured_timings) {
                memcpy(app->captured_timings, timings, sizeof(uint32_t) * count);
                app->captured_timings_size = count;
                app->captured_raw = true;
                app->captured = true;
            }
        }
    }
    if(app->captured) view_dispatcher_send_custom_event(app->dispatcher, EVENT_SIGNAL_CAPTURED);
}

static void learn_stop(RemoteMaster* app) {
    if(app->worker) {
        infrared_worker_rx_stop(app->worker);
        infrared_worker_free(app->worker);
        app->worker = NULL;
    }
}

static bool save_captured_signal(RemoteMaster* app) {
    FlipperFormat* format = flipper_format_file_alloc(app->storage);
    bool opened = false;
    bool ok = false;
    do {
        opened = app->remote_file_created ?
            flipper_format_file_open_append(format, app->device_path) :
            flipper_format_file_open_always(format, app->device_path);
        if(!opened) break;
        if(!app->remote_file_created &&
           !flipper_format_write_header_cstr(format, "IR signals", 1)) break;
        if(!flipper_format_write_string_cstr(format, "name", app->button_name)) break;
        if(app->captured_raw) {
            uint32_t frequency = INFRARED_COMMON_CARRIER_FREQUENCY;
            float duty_cycle = INFRARED_COMMON_DUTY_CYCLE;
            if(!flipper_format_write_string_cstr(format, "type", "raw")) break;
            if(!flipper_format_write_uint32(format, "frequency", &frequency, 1)) break;
            if(!flipper_format_write_float(format, "duty_cycle", &duty_cycle, 1)) break;
            if(!flipper_format_write_uint32(format, "data", app->captured_timings, app->captured_timings_size)) break;
        } else {
            uint8_t address[4] = {
                (uint8_t)(app->captured_message.address),
                (uint8_t)(app->captured_message.address >> 8),
                (uint8_t)(app->captured_message.address >> 16),
                (uint8_t)(app->captured_message.address >> 24)};
            uint8_t command[4] = {
                (uint8_t)(app->captured_message.command),
                (uint8_t)(app->captured_message.command >> 8),
                (uint8_t)(app->captured_message.command >> 16),
                (uint8_t)(app->captured_message.command >> 24)};
            if(!flipper_format_write_string_cstr(format, "type", "parsed")) break;
            if(!flipper_format_write_string_cstr(format, "protocol", infrared_get_protocol_name(app->captured_message.protocol))) break;
            if(!flipper_format_write_hex(format, "address", address, sizeof(address))) break;
            if(!flipper_format_write_hex(format, "command", command, sizeof(command))) break;
        }
        ok = true;
    } while(false);
    if(opened) flipper_format_file_close(format);
    flipper_format_free(format);
    if(ok) {
        app->remote_file_created = true;
        app->buttons_saved++;
        free(app->captured_timings);
        app->captured_timings = NULL;
        app->captured_timings_size = 0;
        app->captured = false;
    }
    return ok;
}

static void text_input_result(void* context) {
    RemoteMaster* app = context;
    if(app->text_stage == TextStageRenameButton) {
        char clean_name[32] = {0};
        size_t out = 0;
        for(size_t i = 0; app->button_name[i] && out < sizeof(clean_name) - 1; i++) {
            char ch = app->button_name[i];
            if((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') clean_name[out++] = ch;
            else if(ch == ' ' && out > 0 && clean_name[out - 1] != ' ') clean_name[out++] = ' ';
        }
        while(out > 0 && (clean_name[out - 1] == '_' || clean_name[out - 1] == ' ')) clean_name[--out] = '\0';
        if(out == 0 || !rename_signal_button(app, app->selected_item, clean_name)) {
            show_message(app, "RENAME FAILED", "Could not rename button.");
            app->screen = ScreenManage;
            view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
            refresh_view(app);
        } else {
            size_t renamed_index = app->selected_item;
            scan_signal_names(app);
            if(app->signal_count) app->selected_item = renamed_index < app->signal_count ? renamed_index : app->signal_count - 1;
            app->screen = ScreenManage;
            view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
            refresh_view(app);
        }
    } else if(app->text_stage == TextStageRenameDevice) {
        char new_name[32] = {0};
        size_t out = 0;
        for(size_t i = 0; app->device_name[i] && out < sizeof(new_name) - 1; i++) {
            char ch = app->device_name[i];
            if((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
                new_name[out++] = ch;
            } else if(ch == ' ' && out > 0 && new_name[out - 1] != '_') {
                new_name[out++] = '_';
            }
        }
        while(out > 0 && new_name[out - 1] == '_') new_name[--out] = '\0';
        if(out == 0) {
            show_message(app, "INVALID NAME", "Enter a remote name.");
            app->screen = ScreenManage;
            view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
            refresh_view(app);
            return;
        }
        char new_path[128];
        snprintf(new_path, sizeof(new_path), "%s/%s.ir", IR_DIR, new_name);
        if(strcmp(new_path, app->rename_old_path) == 0) {
            app->screen = ScreenManage;
            view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
            refresh_view(app);
            return;
        }
        FS_Error result = storage_common_rename(
            app->storage, app->rename_old_path, new_path);
        if(result == FSE_OK) {
            char old_layout[160];
            char new_layout[160];
            int old_len = snprintf(old_layout, sizeof(old_layout), "%s.layout", app->rename_old_path);
            int new_len = snprintf(new_layout, sizeof(new_layout), "%s.layout", new_path);
            if(old_len > 0 && new_len > 0 &&
               (size_t)old_len < sizeof(old_layout) && (size_t)new_len < sizeof(new_layout)) {
                storage_common_rename(app->storage, old_layout, new_layout);
            }
            furi_string_set_str(app->selected_file, new_path);
            show_message(app, "REMOTE RENAMED", "Remote name updated.");
            app->screen = ScreenManage;
        } else {
            show_message(app, "RENAME FAILED", "Name may already exist.");
            app->screen = ScreenManage;
        }
        view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
        refresh_view(app);
    } else if(app->text_stage == TextStageDevice) {
        size_t out = 0;
        for(size_t i = 0; app->device_name[i] && out < sizeof(app->device_name) - 1; i++) {
            char ch = app->device_name[i];
            if((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
                app->device_path[out++] = ch;
            } else if(ch == ' ' && out > 0 && app->device_path[out - 1] != '_') {
                app->device_path[out++] = '_';
            }
        }
        while(out > 0 && app->device_path[out - 1] == '_') out--;
        if(out == 0) {
            memcpy(app->device_path, "Remote", 6);
            out = 6;
        }
        memcpy(app->device_path + out, ".ir", 4);
        char full_path[128];
        snprintf(full_path, sizeof(full_path), "%s/%.31s", IR_DIR, app->device_path);
        strlcpy(app->device_path, full_path, sizeof(app->device_path));
        furi_string_set_str(app->selected_file, full_path);
        // A newly-created remote must not inherit an older layout with the same name.
        char stale_layout[160];
        int layout_len = snprintf(stale_layout, sizeof(stale_layout), "%s.layout", full_path);
        if(layout_len > 0 && (size_t)layout_len < sizeof(stale_layout))
            storage_common_remove(app->storage, stale_layout);
        for(size_t i = 0; i < 5; i++) app->dpad_slots[i] = UINT32_MAX;
        app->remote_file_created = false;
        app->buttons_saved = 0;
        learn_start(app);
    } else {
        if(save_captured_signal(app)) {
            learn_start(app);
        } else {
            show_message(app, "SAVE FAILED", "Could not save this\\nremote button.");
            app->screen = ScreenHome;
            view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
            refresh_view(app);
        }
    }
}

static void request_button_name(RemoteMaster* app) {
    app->text_return_screen = ScreenCaptured;
    app->screen = ScreenTextInput;
    app->text_stage = TextStageButton;
    strlcpy(app->button_name, "Power", sizeof(app->button_name));
    text_input_reset(app->text_input);
    text_input_set_header_text(app->text_input, "Name this button");
    text_input_set_result_callback(app->text_input, text_input_result, app,
                                   app->button_name, sizeof(app->button_name), true);
    view_dispatcher_switch_to_view(app->dispatcher, VIEW_TEXT_INPUT);
}

static void request_device_name(RemoteMaster* app) {
    app->text_return_screen = ScreenHome;
    app->screen = ScreenTextInput;
    app->text_stage = TextStageDevice;
    strlcpy(app->device_name, "My Remote", sizeof(app->device_name));
    text_input_reset(app->text_input);
    text_input_set_header_text(app->text_input, "Name this remote");
    text_input_set_result_callback(app->text_input, text_input_result, app,
                                   app->device_name, sizeof(app->device_name), true);
    view_dispatcher_switch_to_view(app->dispatcher, VIEW_TEXT_INPUT);
}

static void request_button_rename(RemoteMaster* app) {
    app->text_return_screen = ScreenManage;
    app->screen = ScreenTextInput;
    const char* current = furi_string_get_cstr(app->signal_names[app->selected_item]);
    strlcpy(app->button_name, current, sizeof(app->button_name));
    app->text_stage = TextStageRenameButton;
    text_input_reset(app->text_input);
    text_input_set_header_text(app->text_input, "Rename button");
    text_input_set_result_callback(app->text_input, text_input_result, app,
                                   app->button_name, sizeof(app->button_name), true);
    view_dispatcher_switch_to_view(app->dispatcher, VIEW_TEXT_INPUT);
}

static void request_remote_rename(RemoteMaster* app) {
    app->text_return_screen = ScreenManage;
    app->screen = ScreenTextInput;
    const char* path = furi_string_get_cstr(app->selected_file);
    strlcpy(app->rename_old_path, path, sizeof(app->rename_old_path));
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t len = strlen(base);
    if(len > 3 && strcmp(base + len - 3, ".ir") == 0) len -= 3;
    if(len >= sizeof(app->device_name)) len = sizeof(app->device_name) - 1;
    memcpy(app->device_name, base, len);
    app->device_name[len] = '\0';
    for(size_t i = 0; i < len; i++) if(app->device_name[i] == '_') app->device_name[i] = ' ';
    app->text_stage = TextStageRenameDevice;
    text_input_reset(app->text_input);
    text_input_set_header_text(app->text_input, "Rename remote");
    text_input_set_result_callback(app->text_input, text_input_result, app,
                                   app->device_name, sizeof(app->device_name), true);
    view_dispatcher_switch_to_view(app->dispatcher, VIEW_TEXT_INPUT);
}

static void learn_start(RemoteMaster* app) {
    free(app->captured_timings);
    app->captured_timings = NULL;
    app->captured_timings_size = 0;
    app->captured = false;
    app->worker = infrared_worker_alloc();
    infrared_worker_rx_enable_signal_decoding(app->worker, true);
    infrared_worker_rx_enable_blink_on_receiving(app->worker, true);
    infrared_worker_rx_set_received_signal_callback(app->worker, infrared_received, app);
    app->screen = ScreenLearn;
    view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
    infrared_worker_rx_start(app->worker);
    refresh_view(app);
}

static bool captured_matches_saved(RemoteMaster* app) {
    if(!app->remote_file_created) return false;
    FuriString* previous_file = furi_string_alloc_set(app->selected_file);
    furi_string_set(app->selected_file, app->device_path);
    bool duplicate = false;
    if(scan_signal_names(app)) {
        for(size_t i = 0; i < app->signal_count && !duplicate; i++) {
            ParsedSignal saved = {0};
            if(!parse_signal(app, i, &saved)) {
                free(saved.timings);
                continue;
            }
            if(app->captured_raw && saved.is_raw) {
                duplicate = saved.frequency == INFRARED_COMMON_CARRIER_FREQUENCY &&
                    saved.timings_size == app->captured_timings_size &&
                    memcmp(saved.timings, app->captured_timings,
                           sizeof(uint32_t) * saved.timings_size) == 0;
            } else if(!app->captured_raw && !saved.is_raw) {
                duplicate = saved.protocol == app->captured_message.protocol &&
                    bytes_to_u32_le(saved.address, 4) == app->captured_message.address &&
                    bytes_to_u32_le(saved.command, 4) == app->captured_message.command;
            }
            free(saved.timings);
        }
    }
    clear_signal_names(app);
    furi_string_set(app->selected_file, furi_string_get_cstr(previous_file));
    furi_string_free(previous_file);
    return duplicate;
}

static bool main_custom_event(void* context, uint32_t event) {
    RemoteMaster* app = context;
    if(event == EVENT_SIGNAL_CAPTURED && app->screen == ScreenLearn) {
        learn_stop(app);
        app->captured_duplicate = captured_matches_saved(app);
        app->screen = ScreenCaptured;
        refresh_view(app);
        return true;
    }
    return false;
}

static uint32_t bytes_to_u32_le(const uint8_t* bytes, uint8_t length) {
    uint32_t value = 0;
    for(uint8_t i = 0; i < length && i < 4; i++) value |= ((uint32_t)bytes[i]) << (8U * i);
    return value;
}

static bool value_fits_bits(uint32_t value, uint8_t bits) {
    if(bits > 32) return false;
    if(bits == 32) return true;
    if(bits == 0) return value == 0;
    return value < (1UL << bits);
}

static void refresh_view(RemoteMaster* app) {
    RemoteViewModel* model = view_get_model(app->view);
    model->app = app;
    view_commit_model(app->view, true);
}

static void show_message(RemoteMaster* app, const char* title, const char* body) {
    DialogMessage* message = dialog_message_alloc();
    dialog_message_set_header(message, title, 64, 8, AlignCenter, AlignTop);
    dialog_message_set_text(message, body, 64, 34, AlignCenter, AlignCenter);
    dialog_message_set_buttons(message, NULL, "OK", NULL);
    dialog_message_show(app->dialogs, message);
    dialog_message_free(message);
    refresh_view(app);
}

static bool dpad_layout_path(RemoteMaster* app, char* path, size_t size) {
    const char* source = furi_string_get_cstr(app->selected_file);
    int written = snprintf(path, size, "%s.layout", source);
    return written > 0 && (size_t)written < size;
}

static void reset_button_positions(RemoteMaster* app) {
    for(size_t i = 0; i < app->signal_count && i < MAX_SIGNALS; i++) {
        app->button_x[i] = (i % 2) ? 66 : 4;
        app->button_y[i] = (uint16_t)(16 + (i / 2) * 22);
    }
}

static void load_dpad_layout(RemoteMaster* app) {
    for(size_t i = 0; i < 5; i++) app->dpad_slots[i] = UINT32_MAX;
    reset_button_positions(app);
    memset(app->button_hidden, 0, sizeof(app->button_hidden));
    char path[160];
    if(!dpad_layout_path(app, path, sizeof(path))) return;
    FlipperFormat* format = flipper_format_file_alloc(app->storage);
    uint32_t slots[5] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    uint32_t* positions = NULL;
    bool have_positions = false;
    uint32_t hidden[MAX_SIGNALS] = {0};
    bool have_hidden = false;
    if(flipper_format_file_open_existing(format, path)) {
        if(flipper_format_read_uint32(format, "dpad", slots, 5)) {
            for(size_t i = 0; i < 5; i++) app->dpad_slots[i] = slots[i] < app->signal_count ? slots[i] : UINT32_MAX;
        }
        if(app->signal_count && app->signal_count <= MAX_SIGNALS) {
            have_hidden = flipper_format_read_uint32(format, "hidden", hidden, (uint16_t)app->signal_count);
            positions = malloc(sizeof(uint32_t) * app->signal_count * 2);
            if(positions && flipper_format_read_uint32(format, "positions", positions, (uint16_t)(app->signal_count * 2))) have_positions = true;
        }
        flipper_format_file_close(format);
    }
    flipper_format_free(format);
    if(have_hidden) for(size_t i = 0; i < app->signal_count; i++) app->button_hidden[i] = hidden[i] != 0;
    if(have_positions) for(size_t i = 0; i < app->signal_count; i++) {
        uint32_t x = positions[i * 2], y = positions[i * 2 + 1];
        if(x >= 4 && x <= 68 && y >= 17 && y <= 30000) { app->button_x[i] = (uint8_t)x; app->button_y[i] = (uint16_t)y; }
    }
    bool legacy_layout = have_positions && app->signal_count > 0;
    for(size_t i = 0; i < app->signal_count && legacy_layout; i++) {
        uint32_t old_x = (i % 2) ? 52 : 17;
        uint32_t old_y = 14 + (i / 2) * 14;
        if(positions[i * 2] != old_x || positions[i * 2 + 1] != old_y) legacy_layout = false;
    }
    free(positions);
    if(legacy_layout) {
        reset_button_positions(app);
        save_dpad_layout(app);
    }
}

static bool save_dpad_layout(RemoteMaster* app) {
    char path[160];
    if(!dpad_layout_path(app, path, sizeof(path)) || app->signal_count > MAX_SIGNALS) return false;
    uint32_t* positions = app->signal_count ? malloc(sizeof(uint32_t) * app->signal_count * 2) : NULL;
    if(app->signal_count && !positions) return false;
    FlipperFormat* format = flipper_format_file_alloc(app->storage);
    bool ok = flipper_format_file_open_always(format, path);
    for(size_t i = 0; i < app->signal_count; i++) { positions[i * 2] = app->button_x[i]; positions[i * 2 + 1] = app->button_y[i]; }
    if(ok) {
        ok = flipper_format_write_header_cstr(format, "Remote Master Layout", 1) && flipper_format_write_uint32(format, "dpad", app->dpad_slots, 5);
        if(ok && app->signal_count) {
            uint32_t hidden[MAX_SIGNALS];
            for(size_t i = 0; i < app->signal_count; i++) hidden[i] = app->button_hidden[i] ? 1U : 0U;
            ok = flipper_format_write_uint32(format, "hidden", hidden, (uint16_t)app->signal_count) &&
                 flipper_format_write_uint32(format, "positions", positions, (uint16_t)(app->signal_count * 2));
        }
        flipper_format_file_close(format);
    }
    free(positions);
    flipper_format_free(format);
    return ok;
}
static void clear_signal_names(RemoteMaster* app) {
    if(app->signal_names) {
        for(size_t i = 0; i < app->signal_count; i++) furi_string_free(app->signal_names[i]);
        free(app->signal_names);
    }
    app->signal_names = NULL;
    app->signal_count = 0;
    app->selected_item = 0;
}

static bool scan_signal_names(RemoteMaster* app) {
    clear_signal_names(app);
    FlipperFormat* format = flipper_format_file_alloc(app->storage);
    FuriString* name = furi_string_alloc();
    size_t capacity = 0;
    bool opened = flipper_format_file_open_existing(format, furi_string_get_cstr(app->selected_file));
    if(opened && flipper_format_rewind(format)) {
        while(flipper_format_read_string(format, "name", name)) {
            if(app->signal_count >= MAX_SIGNALS) break;
            if(app->signal_count == capacity) {
                size_t next_capacity = capacity ? capacity * 2 : 24;
                FuriString** next = realloc(app->signal_names, sizeof(FuriString*) * next_capacity);
                if(!next) break;
                app->signal_names = next;
                capacity = next_capacity;
            }
            app->signal_names[app->signal_count++] = furi_string_alloc_set(name);
        }
    }
    if(opened) flipper_format_file_close(format);
    furi_string_free(name);
    flipper_format_free(format);
    return app->signal_count > 0;
}

static bool parse_signal(RemoteMaster* app, size_t index, ParsedSignal* signal) {
    memset(signal, 0, sizeof(ParsedSignal));
    FlipperFormat* format = flipper_format_file_alloc(app->storage);
    FuriString* value = furi_string_alloc();
    FuriString* type = furi_string_alloc();
    FuriString* protocol_name = furi_string_alloc();
    bool opened = false;
    bool ok = false;
    do {
        opened = flipper_format_file_open_existing(format, furi_string_get_cstr(app->selected_file));
        if(!opened || !flipper_format_rewind(format)) break;
        for(size_t i = 0; i <= index; i++) {
            if(!flipper_format_read_string(format, "name", value)) {
                furi_string_set_str(value, "");
                break;
            }
        }
        if(furi_string_empty(value) || !flipper_format_read_string(format, "type", type)) break;

        if(furi_string_equal_str(type, "raw")) {
            uint32_t count = 0;
            if(!flipper_format_read_uint32(format, "frequency", &signal->frequency, 1)) break;
            if(!flipper_format_read_float(format, "duty_cycle", &signal->duty_cycle, 1)) break;
            if(!flipper_format_get_value_count(format, "data", &count) || count == 0 || count > MAX_TIMINGS) break;
            signal->timings = malloc(sizeof(uint32_t) * count);
            if(!signal->timings) break;
            if(!flipper_format_read_uint32(format, "data", signal->timings, count)) {
                free(signal->timings);
                signal->timings = NULL;
                break;
            }
            signal->is_raw = true;
            signal->timings_size = count;
            ok = true;
        } else if(furi_string_equal_str(type, "parsed")) {
            if(!flipper_format_read_string(format, "protocol", protocol_name)) break;
            InfraredProtocol protocol = infrared_get_protocol_by_name(furi_string_get_cstr(protocol_name));
            if(!infrared_is_protocol_valid(protocol)) break;
            /* .ir stores parsed address and command as four-byte hex fields. */
            if(!flipper_format_read_hex(format, "address", signal->address, 4)) break;
            if(!flipper_format_read_hex(format, "command", signal->command, 4)) break;
            uint32_t address = bytes_to_u32_le(signal->address, 4);
            uint32_t command = bytes_to_u32_le(signal->command, 4);
            if(!value_fits_bits(address, infrared_get_protocol_address_length(protocol)) ||
               !value_fits_bits(command, infrared_get_protocol_command_length(protocol))) break;
            signal->protocol = protocol;
            signal->address_len = 4;
            signal->command_len = 4;
            ok = true;
        }
    } while(false);
    if(opened) flipper_format_file_close(format);
    furi_string_free(value);
    furi_string_free(type);
    furi_string_free(protocol_name);
    flipper_format_free(format);
    return ok;
}


static bool rename_signal_button(RemoteMaster* app, size_t index, const char* new_name) {
    char original[128];
    char temporary[128];
    char backup[128];
    strlcpy(original, furi_string_get_cstr(app->selected_file), sizeof(original));
    if(snprintf(temporary, sizeof(temporary), "%s.tmp", original) >= (int)sizeof(temporary) ||
       snprintf(backup, sizeof(backup), "%s.bak", original) >= (int)sizeof(backup)) return false;

    storage_common_remove(app->storage, temporary);
    storage_common_remove(app->storage, backup);

    FlipperFormat* output = flipper_format_file_alloc(app->storage);
    bool output_open = flipper_format_file_open_always(output, temporary);
    bool ok = output_open && flipper_format_write_header_cstr(output, "IR signals", 1);

    for(size_t i = 0; ok && i < app->signal_count; i++) {
        ParsedSignal signal = {0};
        if(!parse_signal(app, i, &signal)) {
            free(signal.timings);
            ok = false;
            break;
        }

        const char* name = (i == index) ? new_name : furi_string_get_cstr(app->signal_names[i]);
        ok = flipper_format_write_string_cstr(output, "name", name);
        if(ok && signal.is_raw) {
            ok = flipper_format_write_string_cstr(output, "type", "raw") &&
                 flipper_format_write_uint32(output, "frequency", &signal.frequency, 1) &&
                 flipper_format_write_float(output, "duty_cycle", &signal.duty_cycle, 1) &&
                 flipper_format_write_uint32(output, "data", signal.timings, (uint16_t)signal.timings_size);
        } else if(ok) {
            ok = flipper_format_write_string_cstr(output, "type", "parsed") &&
                 flipper_format_write_string_cstr(output, "protocol", infrared_get_protocol_name(signal.protocol)) &&
                 flipper_format_write_hex(output, "address", signal.address, 4) &&
                 flipper_format_write_hex(output, "command", signal.command, 4);
        }
        free(signal.timings);
    }

    if(output_open) flipper_format_file_close(output);
    flipper_format_free(output);

    if(!ok) {
        storage_common_remove(app->storage, temporary);
        return false;
    }

    if(storage_common_rename(app->storage, original, backup) != FSE_OK) {
        storage_common_remove(app->storage, temporary);
        return false;
    }
    if(storage_common_rename(app->storage, temporary, original) != FSE_OK) {
        storage_common_rename(app->storage, backup, original);
        storage_common_remove(app->storage, temporary);
        return false;
    }
    storage_common_remove(app->storage, backup);
    return true;
}

static bool remove_signal_button(RemoteMaster* app, size_t index) {
    if(index >= app->signal_count) return false;
    char original[128], temporary[128], backup[128];
    strlcpy(original, furi_string_get_cstr(app->selected_file), sizeof(original));
    if(snprintf(temporary, sizeof(temporary), "%s.tmp", original) >= (int)sizeof(temporary) ||
       snprintf(backup, sizeof(backup), "%s.bak", original) >= (int)sizeof(backup)) return false;

    storage_common_remove(app->storage, temporary);
    storage_common_remove(app->storage, backup);
    FlipperFormat* output = flipper_format_file_alloc(app->storage);
    bool output_open = flipper_format_file_open_always(output, temporary);
    bool ok = output_open && flipper_format_write_header_cstr(output, "IR signals", 1);
    for(size_t i = 0; ok && i < app->signal_count; i++) {
        if(i == index) continue;
        ParsedSignal signal = {0};
        if(!parse_signal(app, i, &signal)) {
            free(signal.timings);
            ok = false;
            break;
        }
        ok = flipper_format_write_string_cstr(output, "name", furi_string_get_cstr(app->signal_names[i]));
        if(ok && signal.is_raw) {
            ok = flipper_format_write_string_cstr(output, "type", "raw") &&
                 flipper_format_write_uint32(output, "frequency", &signal.frequency, 1) &&
                 flipper_format_write_float(output, "duty_cycle", &signal.duty_cycle, 1) &&
                 flipper_format_write_uint32(output, "data", signal.timings, (uint16_t)signal.timings_size);
        } else if(ok) {
            ok = flipper_format_write_string_cstr(output, "type", "parsed") &&
                 flipper_format_write_string_cstr(output, "protocol", infrared_get_protocol_name(signal.protocol)) &&
                 flipper_format_write_hex(output, "address", signal.address, 4) &&
                 flipper_format_write_hex(output, "command", signal.command, 4);
        }
        free(signal.timings);
    }
    if(output_open) flipper_format_file_close(output);
    flipper_format_free(output);
    if(!ok) {
        storage_common_remove(app->storage, temporary);
        return false;
    }
    if(storage_common_rename(app->storage, original, backup) != FSE_OK) {
        storage_common_remove(app->storage, temporary);
        return false;
    }
    if(storage_common_rename(app->storage, temporary, original) != FSE_OK) {
        storage_common_rename(app->storage, backup, original);
        storage_common_remove(app->storage, temporary);
        return false;
    }
    storage_common_remove(app->storage, backup);
    return true;
}

static bool transmit_signal(RemoteMaster* app, size_t index) {
    ParsedSignal* signal = malloc(sizeof(ParsedSignal));
    if(!signal) return false;
    bool ok = parse_signal(app, index, signal);
    if(ok) {
        if(signal->is_raw) {
            infrared_send_raw_ext(signal->timings, signal->timings_size, true,
                                  signal->frequency, signal->duty_cycle);
        } else {
            InfraredMessage message = {
                .protocol = signal->protocol,
                .address = bytes_to_u32_le(signal->address, signal->address_len),
                .command = bytes_to_u32_le(signal->command, signal->command_len),
                .repeat = false,
            };
            infrared_send(&message, 2);
        }
    }
    free(signal->timings);
    free(signal);
    return ok;
}


static void clear_remote_files(RemoteMaster* app) {
    if(app->remote_files) {
        for(size_t i = 0; i < app->remote_count; i++) furi_string_free(app->remote_files[i]);
        free(app->remote_files);
    }
    app->remote_files = NULL;
    app->remote_count = 0;
    app->remote_selected = 0;
    app->remote_scroll = 0;
}
static bool scan_remote_files(RemoteMaster* app) {
    clear_remote_files(app);
    File* dir = storage_file_alloc(app->storage);
    char filename[256];
    FileInfo info;
    size_t capacity = 0;
    bool opened = storage_dir_open(dir, IR_DIR);
    if(opened) {
        while(storage_dir_read(dir, &info, filename, sizeof(filename))) {
            const char* name = filename;
            size_t len = strlen(name);
            if((info.flags & FSF_DIRECTORY) || len < 4 || strcmp(name + len - 3, ".ir") != 0) continue;
            if(app->remote_count == capacity) {
                size_t next_capacity = capacity ? capacity * 2 : 12;
                FuriString** next = realloc(app->remote_files, sizeof(FuriString*) * next_capacity);
                if(!next) break;
                app->remote_files = next;
                capacity = next_capacity;
            }
            app->remote_files[app->remote_count] = furi_string_alloc_set(name);
            app->remote_count++;
        }
        storage_dir_close(dir);
    }
    storage_file_free(dir);
    return app->remote_count > 0;
}
static void open_selected_remote(RemoteMaster* app) {
    if(app->remote_selected >= app->remote_count) return;
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", IR_DIR, furi_string_get_cstr(app->remote_files[app->remote_selected]));
    furi_string_set_str(app->selected_file, path);
    if(scan_signal_names(app)) {
        load_dpad_layout(app);
        app->screen = ScreenSignals;
        app->selected_item = 0;
        app->layout_scroll = 0;
        for(size_t i = 0; i < app->signal_count; i++) {
            if(strcasecmp(furi_string_get_cstr(app->signal_names[i]), "power") == 0) {
                app->selected_item = i;
                break;
            }
        }
        keep_selected_visible(app);
    } else {
        app->screen = ScreenRemotePicker;
        show_message(app, "EMPTY REMOTE", "No readable buttons found.");
    }
    refresh_view(app);
}
static const char* remote_type_label(const char* name) {
    if(strstr(name, "TV") || strstr(name, "tv")) return "TV";
    if(strstr(name, "Projector") || strstr(name, "projector")) return "PROJ";
    if(strstr(name, "Sound") || strstr(name, "sound") || strstr(name, "Audio") || strstr(name, "audio")) return "AUDIO";
    if(strstr(name, "AC") || strstr(name, "Air") || strstr(name, "air")) return "CLIMATE";
    if(strstr(name, "Kodi") || strstr(name, "Media") || strstr(name, "media")) return "MEDIA";
    return "REMOTE";
}
static void draw_remote_picker(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "MY REMOTES");
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    if(app->remote_count == 0) {
        canvas_draw_str(canvas, 8, 31, "No saved remotes yet.");
        canvas_draw_str(canvas, 8, 44, "Choose LEARN IR first.");
    } else {
        size_t first = app->remote_scroll;
        size_t last = first + 5;
        if(last > app->remote_count) last = app->remote_count;
        for(size_t i = first; i < last; i++) {
            int y = 16 + (int)(i - first) * 9;
            const char* filename = furi_string_get_cstr(app->remote_files[i]);
            char title[28];
            strlcpy(title, filename, sizeof(title));
            size_t len = strlen(title);
            if(len > 3 && strcmp(title + len - 3, ".ir") == 0) title[len - 3] = '\0';
            for(size_t j = 0; title[j]; j++) if(title[j] == '_') title[j] = ' ';
            if(i == app->remote_selected) {
                canvas_set_color(canvas, ColorBlack);
                canvas_draw_rbox(canvas, 2, y, 124, 9, 2);
                canvas_set_color(canvas, ColorWhite);
            } else canvas_set_color(canvas, ColorBlack);
            canvas_draw_str(canvas, 5, y + 7, remote_type_label(title));
            canvas_draw_str(canvas, 43, y + 7, title);
        }
    }
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, 4, 63, "OK OPEN   BACK RETURN");
}
static void draw_home(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 5, 10, "REMOTE MASTER");
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 5, 23, "IR REMOTE CENTRE");

    const char* labels[4] = {"IR LIBRARY", "LEARN IR", "MACROS", ""};
    const int xs[3] = {4, 66, 4};
    const int ys[3] = {26, 26, 43};
    for(uint8_t i = 0; i < 3; i++) {
        if(app->selected_item == i) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_rbox(canvas, xs[i], ys[i], 58, 13, 2);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_rframe(canvas, xs[i], ys[i], 58, 13, 2);
        }
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, xs[i] + 29, ys[i] + 8, AlignCenter, AlignCenter, labels[i]);
    }
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, 4, 63, "D-PAD MOVE     OK OPEN");
}

static void draw_manage(Canvas* canvas, RemoteMaster* app) {
    static const char* labels[8] = {
        "EDIT BUTTON NAME", "ADD / LEARN BUTTON", "EDIT REMOTE NAME",
        "REMOVE BUTTON", "ASSIGN D-PAD", "MOVE BUTTON", "DELETE SAVED REMOTE",
        "HIDE / SHOW D-PAD BUTTON"
    };
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 4, 9, "MANAGE REMOTE");
    canvas_draw_line(canvas, 0, 12, 127, 12);
    // Four clear rows at a time; the remaining actions are reached by scrolling.
    for(size_t row = 0; row < 4; row++) {
        size_t i = app->manage_scroll + row;
        if(i >= 8) break;
        int y = 15 + (int)row * 11;
        if(i == app->manage_selected) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_box(canvas, 3, y, 122, 10);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
        }
        canvas_draw_str(canvas, 8, y + 8, labels[i]);
    }
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, 4, 63, "UP/DOWN   OK SELECT");
}


static void draw_confirm_delete_remote(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 12, AlignCenter, AlignCenter, "DELETE REMOTE?");
    canvas_set_font(canvas, FontSecondary);
    const char* path = furi_string_get_cstr(app->selected_file);
    const char* name = strrchr(path, '/');
    name = name ? name + 1 : path;
    char label[22];
    strlcpy(label, name, sizeof(label));
    size_t len = strlen(label);
    if(len > 3 && strcmp(label + len - 3, ".ir") == 0) label[len - 3] = '\0';
    canvas_draw_str_aligned(canvas, 64, 28, AlignCenter, AlignCenter, label);
    canvas_draw_str_aligned(canvas, 64, 42, AlignCenter, AlignCenter, "This cannot be undone.");
    canvas_draw_str_aligned(canvas, 64, 61, AlignCenter, AlignCenter, "OK DELETE   BACK CANCEL");
}

static void keep_selected_visible(RemoteMaster* app) {
    if(app->signal_count == 0) { app->layout_scroll = 0; return; }
    size_t row = app->selected_item / 2;
    size_t top = row * 22;
    if(top < app->layout_scroll) app->layout_scroll = top;
    else if(top + 19 > app->layout_scroll + 43) app->layout_scroll = top + 19 - 43;
    size_t rows = (app->signal_count + 1) / 2;
    size_t max_scroll = rows > 2 ? (rows - 2) * 22 : 0;
    if(app->layout_scroll > max_scroll) app->layout_scroll = max_scroll;
}

static void draw_remote_button(Canvas* canvas, RemoteMaster* app, size_t index) {
    if(app->button_hidden[index]) return;
    int x = (index % 2) ? 66 : 4;
    int y = 16 + (int)((index / 2) * 22) - (int)app->layout_scroll;
    if(y + 19 < 13 || y > 59) return;
    bool selected = index == app->selected_item;
    canvas_set_color(canvas, ColorBlack);
    if(selected) canvas_draw_rbox(canvas, x, y, 58, 19, 3);
    else canvas_draw_rframe(canvas, x, y, 58, 19, 3);
    if(selected) canvas_set_color(canvas, ColorWhite);
    const char* name = furi_string_get_cstr(app->signal_names[index]);
    char label[20];
    strlcpy(label, name, sizeof(label));
    canvas_set_font(canvas, FontSecondary);
    while(canvas_string_width(canvas, label) > 54 && strlen(label) > 1) label[strlen(label) - 1] = '\0';
    canvas_draw_str_aligned(canvas, x + 29, y + 12, AlignCenter, AlignCenter, label);
}

static void draw_signals(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 3, 9, "REMOTE");
    canvas_draw_str_aligned(canvas, 124, 9, AlignRight, AlignBottom, "MASTER");
    char position[12];
    snprintf(position, sizeof(position), "%u/%u", (unsigned)(app->selected_item + 1), (unsigned)app->signal_count);
    canvas_draw_str_aligned(canvas, 64, 9, AlignCenter, AlignBottom, position);
    for(size_t i = 0; i < app->signal_count; i++) draw_remote_button(canvas, app, i);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, 3, 63, "OK SEND   HOLD OK: EDIT");
}
static void draw_dpad_assign(Canvas* canvas, RemoteMaster* app) {
    static const char* names[5] = {"UP", "LEFT", "OK / SELECT", "RIGHT", "DOWN"};
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 5, 10, "ASSIGN D-PAD");
    canvas_set_font(canvas, FontSecondary);
    for(size_t i = 0; i < 5; i++) {
        int y = 16 + (int)i * 9;
        if(app->dpad_selected == i) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_rbox(canvas, 4, y, 120, 9, 2);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_rframe(canvas, 4, y, 120, 9, 2);
        }
        char line[28];
        if(app->dpad_slots[i] < app->signal_count) {
            snprintf(line, sizeof(line), "%s: %.15s", names[i],
                     furi_string_get_cstr(app->signal_names[app->dpad_slots[i]]));
        } else {
            snprintf(line, sizeof(line), "%s: (not assigned)", names[i]);
        }
        canvas_draw_str(canvas, 8, y + 7, line);
    }
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, 4, 63, "OK CHOOSE   BACK RETURN");
}

static void draw_dpad_choose(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 5, 10, "CHOOSE COMMAND");
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    char heading[24];
    snprintf(heading, sizeof(heading), "D-pad position %u", (unsigned)(app->dpad_selected + 1));
    canvas_draw_str(canvas, 5, 22, heading);
    size_t first = app->layout_scroll / 10;
    size_t last = (app->layout_scroll + 30) / 10 + 1;
    if(last > app->signal_count) last = app->signal_count;
    for(size_t i = first; i < last; i++) {
        int y = 26 + (int)(i * 10 - app->layout_scroll);
        if(i == app->selected_item) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_rbox(canvas, 4, y - 7, 120, 9, 2);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
        }
        canvas_draw_str(canvas, 8, y, furi_string_get_cstr(app->signal_names[i]));
    }
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, 4, 63, "OK ASSIGN   BACK CANCEL");
}

static void draw_move_button(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 5, 10, "POSITION BUTTON");
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    char line[32];
    snprintf(line, sizeof(line), "%.18s", furi_string_get_cstr(app->signal_names[app->move_source]));
    canvas_draw_str(canvas, 5, 24, line);
    canvas_draw_rframe(canvas, 12, 28, 104, 26, 3);
    size_t max_y = 14;
    for(size_t i = 0; i < app->signal_count; i++)
        if(app->button_y[i] > max_y) max_y = app->button_y[i];
    size_t span_y = max_y > 14 ? max_y - 14 : 1;
    for(size_t i = 0; i < app->signal_count; i++) {
        int px = 15 + ((int)app->button_x[i] - 4) * 66 / 64;
        int py = 30 + (int)(((size_t)(app->button_y[i] - 14) * 20) / span_y);
        if(i == app->move_source) canvas_draw_rbox(canvas, px, py, 5, 3, 1);
        else canvas_draw_rframe(canvas, px, py, 5, 3, 1);
    }
    canvas_draw_rframe(canvas, 91, 31, 7, 5, 1);
    canvas_draw_rframe(canvas, 99, 31, 7, 5, 1);
    canvas_draw_rframe(canvas, 95, 37, 7, 5, 1);
    canvas_set_color(canvas, ColorBlack);
    snprintf(line, sizeof(line), "X:%u Y:%u", app->button_x[app->move_source], app->button_y[app->move_source]);
    canvas_draw_str(canvas, 5, 61, line);
    canvas_draw_str_aligned(canvas, 123, 61, AlignRight, AlignBottom, "ARROWS MOVE  OK SAVE");
}
static void draw_confirm_remove(Canvas* canvas, RemoteMaster* app) {
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 5, 10, "REMOVE BUTTON?");
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    const char* name = app->signal_count ?
        furi_string_get_cstr(app->signal_names[app->selected_item]) : "";
    canvas_draw_str(canvas, 8, 29, name);
    canvas_draw_str(canvas, 8, 43, "Only from this remote.");
    canvas_draw_str(canvas, 8, 56, "OK REMOVE   BACK CANCEL");
}

static void draw_learn(Canvas* canvas, RemoteMaster* app) {
    bool captured = app->screen == ScreenCaptured;
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 14);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 5, 10, captured ? "SIGNAL CAPTURED" : "LEARN REMOTE");
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    char count_label[28];
    snprintf(count_label, sizeof(count_label), "Saved buttons: %u", (unsigned)app->buttons_saved);
    canvas_draw_str(canvas, 8, 25, count_label);
    if(captured && app->captured_duplicate) {
        canvas_draw_str(canvas, 8, 38, "Already saved!");
        canvas_draw_str(canvas, 8, 49, "OK = continue learning");
        canvas_draw_str(canvas, 8, 62, "BACK = retry");
    } else if(captured) {
        canvas_draw_str(canvas, 8, 38, "Button received!");
        canvas_draw_str(canvas, 8, 49, "OK = name and save");
        canvas_draw_str(canvas, 8, 62, "BACK = retry button");
    } else {
        canvas_draw_str(canvas, 8, 36, "Point original remote");
        canvas_draw_str(canvas, 8, 47, "at Flipper IR window");
        canvas_draw_str(canvas, 8, 58, "Press one button");
    }
}

static void main_draw(Canvas* canvas, void* model_ptr) {
    RemoteViewModel* model = model_ptr;
    RemoteMaster* app = model->app;
    if(!app) return;
    if(app->screen == ScreenRemotePicker) draw_remote_picker(canvas, app);
    else if(app->screen == ScreenHome) draw_home(canvas, app);
    else if(app->screen == ScreenSignals) draw_signals(canvas, app);
    else if(app->screen == ScreenManage) draw_manage(canvas, app);
    else if(app->screen == ScreenConfirmDeleteRemote) draw_confirm_delete_remote(canvas, app);
    else if(app->screen == ScreenConfirmRemove) draw_confirm_remove(canvas, app);
    else if(app->screen == ScreenDpadAssign) draw_dpad_assign(canvas, app);
    else if(app->screen == ScreenDpadChoose) draw_dpad_choose(canvas, app);
    else if(app->screen == ScreenMoveButton) draw_move_button(canvas, app);
    else draw_learn(canvas, app);
}

static void show_home(RemoteMaster* app) {
    app->screen = ScreenHome;
    app->selected_item = 0;
    refresh_view(app);
}

static bool position_is_clear(RemoteMaster* app, size_t moving, uint8_t x, uint16_t y) {
    for(size_t i = 0; i < app->signal_count; i++) {
        if(i == moving) continue;
        int ox = app->button_x[i];
        int oy = app->button_y[i];
        if((int)x < ox + 32 && (int)x + 32 > ox &&
           (int)y < oy + 12 && (int)y + 12 > oy) return false;
    }
    return true;
}

static bool layout_positions_clear(RemoteMaster* app) {
    for(size_t i = 0; i < app->signal_count; i++) {
        if(!position_is_clear(app, i, app->button_x[i], app->button_y[i])) return false;
    }
    return true;
}

static size_t find_spatial_neighbor(RemoteMaster* app, size_t current, InputKey key) {
    if(current >= app->signal_count) return SIZE_MAX;
    int cx = (int)(current % 2) * 62 + 33;
    int cy = 25 + (int)(current / 2) * 22;
    size_t best = SIZE_MAX;
    uint32_t best_score = UINT32_MAX;
    for(size_t i = 0; i < app->signal_count; i++) {
        if(i == current) continue;
        if(app->button_hidden[i]) continue;
        int dx = (int)(i % 2) * 62 + 33 - cx;
        int dy = 25 + (int)(i / 2) * 22 - cy;
        int primary = 0;
        int secondary = 0;
        if(key == InputKeyUp) { if(dy >= 0) continue; primary = -dy; secondary = abs(dx); }
        else if(key == InputKeyDown) { if(dy <= 0) continue; primary = dy; secondary = abs(dx); }
        else if(key == InputKeyLeft) { if(dx >= 0) continue; primary = -dx; secondary = abs(dy); }
        else if(key == InputKeyRight) { if(dx <= 0) continue; primary = dx; secondary = abs(dy); }
        else continue;
        uint32_t score = (uint32_t)primary * 4U + (uint32_t)secondary;
        if(score < best_score) { best_score = score; best = i; }
    }
    return best;
}

static bool main_input(InputEvent* event, void* context) {
    RemoteMaster* app = context;
    if(app->screen == ScreenSignals && event->key == InputKeyOk &&
       event->type == InputTypeLong) {
        app->screen = ScreenManage;
        app->manage_selected = 0;
        refresh_view(app);
        return true;
    }
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return false;

    if(app->screen == ScreenRemotePicker) {
        if(event->key == InputKeyBack) {
            clear_remote_files(app);
            show_home(app);
            return true;
        }
        if(event->key == InputKeyUp && app->remote_selected > 0) app->remote_selected--;
        else if(event->key == InputKeyDown && app->remote_selected + 1 < app->remote_count) app->remote_selected++;
        else if(event->key == InputKeyOk && app->remote_count) {
            open_selected_remote(app);
            return true;
        }
        if(app->remote_selected < app->remote_scroll) app->remote_scroll = app->remote_selected;
        if(app->remote_selected >= app->remote_scroll + 5) app->remote_scroll = app->remote_selected - 4;
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenLearn) return false;
    if(app->screen == ScreenConfirmDeleteRemote) {
        if(event->key == InputKeyBack) {
            app->screen = ScreenManage;
            refresh_view(app);
            return true;
        }
        if(event->key == InputKeyOk) {
            char layout_path[160];
            const char* original = furi_string_get_cstr(app->selected_file);
            int written = snprintf(layout_path, sizeof(layout_path), "%s.layout", original);
            FS_Error result = storage_common_remove(app->storage, original);
            if(result == FSE_OK) {
                if(written > 0 && (size_t)written < sizeof(layout_path))
                    storage_common_remove(app->storage, layout_path);
                clear_signal_names(app);
                clear_remote_files(app);
                scan_remote_files(app);
                app->screen = ScreenRemotePicker;
                show_message(app, "REMOTE DELETED", "Saved remote removed.");
            } else {
                app->screen = ScreenManage;
                show_message(app, "DELETE FAILED", "Remote file was kept.");
            }
            refresh_view(app);
            return true;
        }
        return true;
    }
    if(app->screen == ScreenConfirmRemove) {
        if(event->key == InputKeyBack) {
            app->screen = ScreenManage;
            refresh_view(app);
            return true;
        }
        if(event->key == InputKeyOk) {
            size_t removed = app->selected_item;
            if(remove_signal_button(app, removed)) {
                for(size_t i = removed; i + 1 < app->signal_count; i++) {
                    app->button_x[i] = app->button_x[i + 1];
                    app->button_y[i] = app->button_y[i + 1];
                    app->button_hidden[i] = app->button_hidden[i + 1];
                }
                scan_signal_names(app);
                app->button_hidden[app->signal_count] = false;
                for(size_t i = 0; i < 5; i++) {
                    if(app->dpad_slots[i] == removed) app->dpad_slots[i] = UINT32_MAX;
                    else if(app->dpad_slots[i] != UINT32_MAX && app->dpad_slots[i] > removed) app->dpad_slots[i]--;
                }
                save_dpad_layout(app);
                if(app->signal_count) {
                    app->selected_item = removed < app->signal_count ? removed : app->signal_count - 1;
                    keep_selected_visible(app);
                } else {
                    app->selected_item = 0;
                    app->layout_scroll = 0;
                }
                app->screen = app->signal_count ? ScreenSignals : ScreenHome;
            } else {
                app->screen = ScreenManage;
                show_message(app, "REMOVE FAILED", "Original remote kept safe.");
            }
            refresh_view(app);
            return true;
        }
        return true;
    }
    if(app->screen == ScreenMoveButton) {
        size_t i = app->move_source;
        if(event->key == InputKeyBack) { app->screen = ScreenManage; refresh_view(app); return true; }
        uint8_t next_x = app->button_x[i];
        uint16_t next_y = app->button_y[i];
        if(event->key == InputKeyUp && next_y > 14) next_y = next_y >= 18 ? next_y - 4 : 14;
        else if(event->key == InputKeyDown && next_y < 30000) next_y = (uint16_t)(next_y + 4);
        else if(event->key == InputKeyLeft && next_x > 4) next_x -= 4;
        else if(event->key == InputKeyRight && next_x < 68) next_x += 4;
        if(next_x != app->button_x[i] || next_y != app->button_y[i]) {
            app->button_x[i] = next_x;
            app->button_y[i] = next_y;
        }
        else if(event->key == InputKeyOk) {
            if(!layout_positions_clear(app)) {
                show_message(app, "BUTTONS OVERLAP", "Move keys apart before saving.");
                refresh_view(app);
                return true;
            }
            if(save_dpad_layout(app)) { app->screen = ScreenSignals; app->selected_item = i; keep_selected_visible(app); }
            else { app->screen = ScreenManage; show_message(app, "SAVE FAILED", "Layout was not saved."); }
            refresh_view(app); return true;
        } else if(event->key != InputKeyUp && event->key != InputKeyDown && event->key != InputKeyLeft && event->key != InputKeyRight) return false;
        refresh_view(app); return true;
    }
    if(app->screen == ScreenDpadAssign) {
        if(event->key == InputKeyUp) app->dpad_selected = (app->dpad_selected + 4) % 5;
        else if(event->key == InputKeyDown) app->dpad_selected = (app->dpad_selected + 1) % 5;
        else if(event->key == InputKeyBack) {
            app->screen = ScreenManage;
            refresh_view(app);
            return true;
        } else if(event->key == InputKeyOk) {
            app->screen = ScreenDpadChoose;
            app->selected_item = 0;
            app->layout_scroll = 0;
            refresh_view(app);
            return true;
        } else return false;
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenDpadChoose) {
        if(event->key == InputKeyUp) {
            if(app->selected_item > 0) app->selected_item--;
            size_t y = app->selected_item * 10;
            if(y < app->layout_scroll) app->layout_scroll = y;
        } else if(event->key == InputKeyDown) {
            if(app->selected_item + 1 < app->signal_count) app->selected_item++;
            size_t y = app->selected_item * 10;
            if(y + 30 > app->layout_scroll + 30) app->layout_scroll = y + 10 - 30;
        } else if(event->key == InputKeyBack) {
            app->screen = ScreenDpadAssign;
            refresh_view(app);
            return true;
        } else if(event->key == InputKeyOk) {
            if(app->selected_item < app->signal_count) {
                app->dpad_slots[app->dpad_selected] = (uint32_t)app->selected_item;
                if(save_dpad_layout(app)) {
                    app->screen = ScreenDpadAssign;
                } else {
                    app->dpad_slots[app->dpad_selected] = UINT32_MAX;
                    show_message(app, "SAVE FAILED", "Could not save D-pad layout.");
                    app->screen = ScreenDpadAssign;
                }
                refresh_view(app);
            }
            return true;
        } else return false;
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenManage) {
        if(event->key == InputKeyUp) app->manage_selected = (app->manage_selected + 7) % 8;
        else if(event->key == InputKeyDown) app->manage_selected = (app->manage_selected + 1) % 8;
        else if(event->key == InputKeyBack) { app->screen = ScreenSignals; refresh_view(app); return true; }
        else if(event->key == InputKeyOk) {
            if(app->manage_selected == 0) request_button_rename(app);
            else if(app->manage_selected == 1) {
                strlcpy(app->device_path, furi_string_get_cstr(app->selected_file), sizeof(app->device_path));
                app->remote_file_created = true;
                app->buttons_saved = app->signal_count;
                learn_start(app);
            } else if(app->manage_selected == 2) request_remote_rename(app);
            else if(app->manage_selected == 3) {
                app->screen = ScreenConfirmRemove;
                refresh_view(app);
            } else if(app->manage_selected == 4) {
                app->screen = ScreenDpadAssign;
                app->dpad_selected = 0;
                refresh_view(app);
            } else if(app->manage_selected == 5) {
                app->screen = ScreenMoveButton;
                app->move_source = app->selected_item;
                app->move_target = app->selected_item;
                refresh_view(app);
            } else if(app->manage_selected == 6) {
                app->screen = ScreenConfirmDeleteRemote;
                refresh_view(app);
            } else {
                bool assigned = false;
                for(size_t slot = 0; slot < 5; slot++) if(app->dpad_slots[slot] == app->selected_item) assigned = true;
                if(!assigned) {
                    show_message(app, "NOT ON D-PAD", "Assign this button first.");
                } else {
                    app->button_hidden[app->selected_item] = !app->button_hidden[app->selected_item];
                    if(save_dpad_layout(app)) {
                        show_message(app, app->button_hidden[app->selected_item] ? "BUTTON HIDDEN" : "BUTTON SHOWN",
                                     app->button_hidden[app->selected_item] ? "D-pad command still works." : "Standalone button restored.");
                    } else {
                        app->button_hidden[app->selected_item] = !app->button_hidden[app->selected_item];
                        show_message(app, "SAVE FAILED", "Layout was not changed.");
                    }
                    app->screen = ScreenSignals;
                }
            }
            return true;
        } else return false;
        if(app->manage_selected < app->manage_scroll) app->manage_scroll = app->manage_selected;
        if(app->manage_selected >= app->manage_scroll + 4) app->manage_scroll = app->manage_selected - 3;
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenCaptured) {
        if(event->key == InputKeyOk) {
            if(app->captured_duplicate) {
                learn_start(app);
            } else {
                request_button_name(app);
            }
            return true;
        }
        if(event->key == InputKeyBack) {
            free(app->captured_timings);
            app->captured_timings = NULL;
            app->captured_timings_size = 0;
            app->captured = false;
            learn_start(app);
            return true;
        }
        return false;
    }

    if(app->screen == ScreenHome) {
        switch(event->key) {
        case InputKeyUp:
            if(app->selected_item == 2) app->selected_item = 0;
            refresh_view(app);
            return true;
        case InputKeyDown:
            if(app->selected_item < 2) app->selected_item = 2;
            refresh_view(app);
            return true;
        case InputKeyLeft:
            if(app->selected_item == 1) app->selected_item = 0;
            refresh_view(app);
            return true;
        case InputKeyRight:
            if(app->selected_item == 0) app->selected_item = 1;
            refresh_view(app);
            return true;
        case InputKeyOk:
            if(app->selected_item == 0) {
                scan_remote_files(app);
                app->screen = ScreenRemotePicker;
                refresh_view(app);
            } else if(app->selected_item == 1) {
                request_device_name(app);
            } else if(app->selected_item == 2) {
                show_message(app, "COMING SOON", "Macro Studio is not\\nbuilt yet.");
            }
            return true;
        default:
            return false;
        }
    }

    if(app->screen == ScreenSignals && app->dpad_focus) {
        if(event->key == InputKeyBack) {
            app->dpad_focus = false;
            refresh_view(app);
            return true;
        }
        size_t slot;
        if(event->key == InputKeyUp) slot = 0;
        else if(event->key == InputKeyLeft) slot = 1;
        else if(event->key == InputKeyOk) slot = 2;
        else if(event->key == InputKeyRight) slot = 3;
        else if(event->key == InputKeyDown) slot = 4;
        else return false;
        if(app->dpad_slots[slot] < app->signal_count) {
            if(transmit_signal(app, app->dpad_slots[slot])) {
                static const NotificationSequence sequence_dpad_sent = {
                    &message_green_255, &message_delay_50, &message_green_0, NULL};
                notification_message(app->notification, &sequence_dpad_sent);
            } else {
                show_message(app, "UNREADABLE SIGNAL", "This command could not be sent.");
            }
        } else {
            show_message(app, "NOT ASSIGNED", "Assign a command in Manage Remote.");
        }
        return true;
    }

    if(app->screen == ScreenSignals) {
        if(event->key == InputKeyUp || event->key == InputKeyDown ||
           event->key == InputKeyLeft || event->key == InputKeyRight) {
            size_t next = find_spatial_neighbor(app, app->selected_item, event->key);
            if(next != SIZE_MAX) {
                app->selected_item = next;
                keep_selected_visible(app);
            } else if(event->key == InputKeyRight) {
                bool any_dpad_assigned = false;
                for(size_t slot = 0; slot < 5; slot++) {
                    if(app->dpad_slots[slot] < app->signal_count) any_dpad_assigned = true;
                }
                if(any_dpad_assigned) app->dpad_focus = true;
            }
            refresh_view(app);
            return true;
        }
    }
    switch(event->key) {
    case InputKeyOk:
        if(transmit_signal(app, app->selected_item)) {
            static const NotificationSequence sequence_remote_sent = {
                &message_green_255, &message_delay_50, &message_green_0, NULL};
            notification_message(app->notification, &sequence_remote_sent);
        }
        else
            show_message(app, "UNREADABLE SIGNAL", "This command could not\\nbe decoded for sending.");
        return true;
    default:
        return false;
    }
}

static bool app_navigation(void* context) {
    RemoteMaster* app = context;
    if(app->screen == ScreenLearn) {
        learn_stop(app);
        if(app->remote_file_created) {
            size_t previous_count = app->signal_count;
            scan_signal_names(app);
            if(app->signal_count > previous_count && app->signal_count <= MAX_SIGNALS) {
                size_t added = app->signal_count - 1;
                app->button_x[added] = (added % 2) ? 66 : 4;
                app->button_y[added] = (uint16_t)(16 + (added / 2) * 22);
                app->button_hidden[added] = false;
                save_dpad_layout(app);
            }
            if(app->signal_count) {
                app->selected_item = app->signal_count - 1;
                keep_selected_visible(app);
            }
            app->screen = ScreenSignals;
        } else {
            app->screen = ScreenHome;
        }
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenCaptured) {
        free(app->captured_timings);
        app->captured_timings = NULL;
        app->captured_timings_size = 0;
        app->captured = false;
        learn_start(app);
        return true;
    }
    if(app->screen == ScreenTextInput) {
        app->screen = app->text_return_screen;
        view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenManage) {
        app->screen = ScreenSignals;
        refresh_view(app);
        return true;
    }
    if(app->screen == ScreenSignals) {
        clear_signal_names(app);
        show_home(app);
        return true;
    }
    return false;
}

static RemoteMaster* app_alloc(void) {
    RemoteMaster* app = malloc(sizeof(RemoteMaster));
    furi_check(app);
    memset(app, 0, sizeof(RemoteMaster));
    app->gui = furi_record_open(RECORD_GUI);
    app->dialogs = furi_record_open(RECORD_DIALOGS);
    app->storage = furi_record_open(RECORD_STORAGE);
    app->notification = furi_record_open(RECORD_NOTIFICATION);
    app->selected_file = furi_string_alloc();
    for(size_t i = 0; i < 5; i++) app->dpad_slots[i] = UINT32_MAX;

    app->dispatcher = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(app->dispatcher, app);
    view_dispatcher_set_navigation_event_callback(app->dispatcher, app_navigation);
    view_dispatcher_set_custom_event_callback(app->dispatcher, main_custom_event);
    app->view = view_alloc();
    app->text_input = text_input_alloc();
    view_dispatcher_add_view(app->dispatcher, VIEW_TEXT_INPUT, text_input_get_view(app->text_input));
    view_set_context(app->view, app);
    view_set_draw_callback(app->view, main_draw);
    view_set_input_callback(app->view, main_input);
    view_allocate_model(app->view, ViewModelTypeLockFree, sizeof(RemoteViewModel));
    refresh_view(app);
    view_dispatcher_add_view(app->dispatcher, VIEW_MAIN, app->view);
    return app;
}

static void app_free(RemoteMaster* app) {
    learn_stop(app);
    free(app->captured_timings);
    clear_signal_names(app);
    clear_remote_files(app);
    view_dispatcher_remove_view(app->dispatcher, VIEW_TEXT_INPUT);
    text_input_free(app->text_input);
    view_dispatcher_remove_view(app->dispatcher, VIEW_MAIN);
    view_free(app->view);
    view_dispatcher_free(app->dispatcher);
    furi_string_free(app->selected_file);
    furi_record_close(RECORD_NOTIFICATION);
    furi_record_close(RECORD_STORAGE);
    furi_record_close(RECORD_DIALOGS);
    furi_record_close(RECORD_GUI);
    free(app);
}

int32_t remote_master_app(void* context) {
    UNUSED(context);
    RemoteMaster* app = app_alloc();
    view_dispatcher_attach_to_gui(app->dispatcher, app->gui, ViewDispatcherTypeFullscreen);
    view_dispatcher_switch_to_view(app->dispatcher, VIEW_MAIN);
    view_dispatcher_run(app->dispatcher);
    app_free(app);
    return 0;
}