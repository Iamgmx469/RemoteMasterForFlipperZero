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
#include <infrared_signal.h>

#define TAG "RemoteMaster"
#define IR_DIR EXT_PATH("infrared")
#define MAX_SIGNALS 2048
#define IR_FILE_HEADER "IR signals file"
#define IR_FILE_VERSION 1

typedef struct {
    bool is_raw;
    InfraredProtocol protocol;
    uint8_t address[4];
    uint8_t command[4];
    uint8_t address_len;
    uint8_t command_len;
    uint32_t frequency;
    float duty_cycle;
    uint32_t timings[MAX_TIMINGS];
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
    FlipperFormat* format = flipper_format_buffered_file_alloc(app->storage);
    FuriString* name = furi_string_alloc();
    FuriString* header = furi_string_alloc();
    uint32_t version = 0;
    size_t capacity = 0;
    bool opened = flipper_format_buffered_file_open_existing(
        format, furi_string_get_cstr(app->selected_file));
    bool valid_header = false;

    if(opened && flipper_format_read_header(format, header, &version)) {
        valid_header = furi_string_equal(header, IR_FILE_HEADER) &&
                       version == IR_FILE_VERSION;
    }

    if(valid_header) {
        while(infrared_signal_read_name(format, name) == InfraredErrorCodeNone) {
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

    if(opened) flipper_format_buffered_file_close(format);
    furi_string_free(header);
    furi_string_free(name);
    flipper_format_free(format);
    return app->signal_count > 0;
}

static bool transmit_signal(RemoteMaster* app, size_t index) {
    InfraredSignal* signal = infrared_signal_alloc();
    FlipperFormat* format = flipper_format_buffered_file_alloc(app->storage);
    bool opened = flipper_format_buffered_file_open_existing(
        format, furi_string_get_cstr(app->selected_file));

    bool ok = opened &&
              infrared_signal_search_by_index_and_read(signal, format, index) ==
                  InfraredErrorCodeNone;

    if(opened) flipper_format_buffered_file_close(format);
    flipper_format_free(format);

    if(ok) {
        infrared_signal_transmit(signal);
    }

    infrared_signal_free(signal);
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
