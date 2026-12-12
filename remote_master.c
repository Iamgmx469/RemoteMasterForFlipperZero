/*
 * Remote Master - Flipper Zero infrared remote centre
 *
 * First milestone:
 *  - Browse .ir files on the SD card
 *  - List saved commands in a selected remote/database
 *  - Transmit decoded and raw IR commands using firmware-exported APIs
 *
 * New signal capture is currently performed with the built-in Infrared app.
 * Save captures as .ir files under /ext/infrared and browse them here.
 */

#include <furi.h>
#include <furi_hal.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include <gui/gui.h>
#include <gui/view_dispatcher.h>
#include <gui/modules/submenu.h>
#include <dialogs/dialogs.h>
#include <storage/storage.h>
#include <flipper_format/flipper_format.h>
#include <infrared.h>
#include <infrared_transmit.h>

#define TAG "RemoteMaster"
#define IR_DIR EXT_PATH("infrared")
#define MAX_SIGNALS 2048
#define MAX_TIMINGS 8192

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

typedef struct {
    Gui* gui;
    DialogsApp* dialogs;
    Storage* storage;
    ViewDispatcher* dispatcher;
    Submenu* menu;
    FuriString* selected_file;
    FuriString** signal_names;
    size_t signal_count;
    bool showing_signals;
} RemoteMaster;

static uint32_t bytes_to_u32_le(const uint8_t* bytes, uint8_t length) {
    uint32_t value = 0;
    for(uint8_t i = 0; i < length && i < 4; i++) {
        value |= ((uint32_t)bytes[i]) << (8U * i);
    }
    return value;
}

static void show_message(RemoteMaster* app, const char* title, const char* body) {
    DialogMessage* message = dialog_message_alloc();
    dialog_message_set_header(message, title, 64, 8, AlignCenter, AlignTop);
    dialog_message_set_text(message, body, 64, 34, AlignCenter, AlignCenter);
    dialog_message_set_buttons(message, NULL, "OK", NULL);
    dialog_message_show(app->dialogs, message);
    dialog_message_free(message);
}

static void clear_signal_names(RemoteMaster* app) {
    if(app->signal_names) {
        for(size_t i = 0; i < app->signal_count; i++) {
            furi_string_free(app->signal_names[i]);
        }
        free(app->signal_names);
    }
    app->signal_names = NULL;
    app->signal_count = 0;
}

static bool scan_signal_names(RemoteMaster* app) {
    clear_signal_names(app);
    FlipperFormat* format = flipper_format_file_alloc(app->storage);
    FuriString* name = furi_string_alloc();
    size_t capacity = 0;
    bool opened = flipper_format_file_open_existing(
        format, furi_string_get_cstr(app->selected_file));

    if(opened && flipper_format_rewind(format)) {
        while(flipper_format_read_string(format, "name", name)) {
            if(app->signal_count >= MAX_SIGNALS) break;
            if(app->signal_count == capacity) {
                size_t next_capacity = capacity ? capacity * 2 : 24;
                FuriString** next = realloc(
                    app->signal_names, sizeof(FuriString*) * next_capacity);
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
        opened = flipper_format_file_open_existing(
            format, furi_string_get_cstr(app->selected_file));
        if(!opened || !flipper_format_rewind(format)) break;

        for(size_t i = 0; i <= index; i++) {
            if(!flipper_format_read_string(format, "name", value)) {
                furi_string_set_str(value, "");
                break;
            }
        }
        if(furi_string_empty(value)) break;
        if(!flipper_format_read_string(format, "type", type)) break;

        if(furi_string_equal_str(type, "raw")) {
            uint32_t timing_count = 0;
            if(!flipper_format_read_uint32(format, "frequency", &signal->frequency, 1)) break;
            if(!flipper_format_read_float(format, "duty_cycle", &signal->duty_cycle, 1)) break;
            if(!flipper_format_get_value_count(format, "data", &timing_count)) break;
            if(timing_count == 0 || timing_count > MAX_TIMINGS) break;
            signal->timings = malloc(sizeof(uint32_t) * timing_count);
            if(!signal->timings) break;
            if(!flipper_format_read_uint32(format, "data", signal->timings, timing_count)) {
                free(signal->timings);
                signal->timings = NULL;
                break;
            }
            signal->is_raw = true;
            signal->timings_size = timing_count;
            ok = true;
        } else if(furi_string_equal_str(type, "parsed")) {
            if(!flipper_format_read_string(format, "protocol", protocol_name)) break;
            InfraredProtocol protocol =
                infrared_get_protocol_by_name(furi_string_get_cstr(protocol_name));
            if(!infrared_is_protocol_valid(protocol)) break;

            uint8_t address_len = infrared_get_protocol_address_length(protocol);
            uint8_t command_len = infrared_get_protocol_command_length(protocol);
            if(address_len == 0 || address_len > 4 || command_len == 0 || command_len > 4) break;
            if(!flipper_format_read_hex(format, "address", signal->address, address_len)) break;
            if(!flipper_format_read_hex(format, "command", signal->command, command_len)) break;

            signal->protocol = protocol;
            signal->address_len = address_len;
            signal->command_len = command_len;
            signal->is_raw = false;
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

static bool transmit_signal(RemoteMaster* app, size_t index) {
    ParsedSignal* signal = malloc(sizeof(ParsedSignal));
    if(!signal) return false;

    bool ok = parse_signal(app, index, signal);
    if(ok) {
        if(signal->is_raw) {
            infrared_send_raw_ext(
                signal->timings,
                signal->timings_size,
                true,
                signal->frequency,
                signal->duty_cycle);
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

static void signal_selected(void* context, uint32_t index) {
    RemoteMaster* app = context;
    if(index >= app->signal_count) return;

    if(transmit_signal(app, index)) {
        submenu_set_header(app->menu, "Sent - select another command");
    } else {
        submenu_set_header(app->menu, "Unsupported or unreadable signal");
    }
}

static void show_home(RemoteMaster* app);

static void browse_library(RemoteMaster* app) {
    FuriString* start = furi_string_alloc();
    furi_string_set_str(start, IR_DIR);

    DialogsFileBrowserOptions options;
    dialog_file_browser_set_basic_options(&options, ".ir", NULL);
    options.base_path = IR_DIR;
    options.skip_assets = false;
    options.hide_dot_files = true;

    bool picked = dialog_file_browser_show(
        app->dialogs, app->selected_file, start, &options);
    furi_string_free(start);

    if(!picked) return;

    if(!scan_signal_names(app)) {
        show_message(app, "No commands found", "This .ir file has no readable commands.");
        return;
    }

    submenu_reset(app->menu);
    submenu_set_header(app->menu, "OK sends the selected command");
    for(size_t i = 0; i < app->signal_count; i++) {
        submenu_add_item(
            app->menu,
            furi_string_get_cstr(app->signal_names[i]),
            (uint32_t)i,
            signal_selected,
            app);
    }
    app->showing_signals = true;
}

static void home_selected(void* context, uint32_t index) {
    RemoteMaster* app = context;

    if(index == 0) {
        browse_library(app);
    } else if(index == 1) {
        show_message(
            app,
            "Capture a signal",
            "Open Infrared > Learn New Remote. Save the remote in /ext/infrared, then browse it here.");
    } else if(index == 2) {
        show_message(
            app,
            "Remote Master",
            "Browse saved .ir remotes and press OK to transmit. Back returns to this menu.");
    }
}

static void show_home(RemoteMaster* app) {
    submenu_reset(app->menu);
    submenu_set_header(app->menu, "REMOTE MASTER");
    submenu_add_item(app->menu, "Browse IR library", 0, home_selected, app);
    submenu_add_item(app->menu, "Capture instructions", 1, home_selected, app);
    submenu_add_item(app->menu, "About and controls", 2, home_selected, app);
    app->showing_signals = false;
}

static bool app_navigation(void* context) {
    RemoteMaster* app = context;
    if(app->showing_signals) {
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
    app->selected_file = furi_string_alloc();

    app->dispatcher = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(app->dispatcher, app);
    view_dispatcher_set_navigation_event_callback(app->dispatcher, app_navigation);

    app->menu = submenu_alloc();
    view_dispatcher_add_view(
        app->dispatcher, 0, submenu_get_view(app->menu));
    show_home(app);

    return app;
}

static void app_free(RemoteMaster* app) {
    clear_signal_names(app);
    view_dispatcher_remove_view(app->dispatcher, 0);
    submenu_free(app->menu);
    view_dispatcher_free(app->dispatcher);
    furi_string_free(app->selected_file);

    furi_record_close(RECORD_STORAGE);
    furi_record_close(RECORD_DIALOGS);
    furi_record_close(RECORD_GUI);
    free(app);
}

int32_t remote_master_app(void* context) {
    UNUSED(context);
    RemoteMaster* app = app_alloc();
    view_dispatcher_attach_to_gui(
        app->dispatcher, app->gui, ViewDispatcherTypeFullscreen);
    view_dispatcher_switch_to_view(app->dispatcher, 0);
    view_dispatcher_run(app->dispatcher);
    app_free(app);
    return 0;
}
