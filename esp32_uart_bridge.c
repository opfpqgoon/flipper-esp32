#include <cli/cli_vcp.h>
#include <dialogs/dialogs.h>
#include <furi.h>
#include <furi_hal.h>
#include <furi_hal_usb_cdc.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdatomic.h>

#define DEFAULT_BAUD 115200
#define RX_BUFFER_SIZE 4096

static const unsigned baud_rates[] = {
    0, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600,
};

typedef enum {
    ScreenBridge,
    ScreenSettings,
    ScreenPinout,
} BridgeScreen;

typedef enum {
    CommandUsb,
    CommandExit,
} BridgeCommand;

typedef enum {
    UsbReady,
    UsbLocked,
    UsbOtherMode,
} BridgeUsbState;

static const GpioPin* const boot_pin = &gpio_ext_pa7;
static const GpioPin* const enable_pin = &gpio_ext_pa6;

enum {
    EventStop = 1 << 0,
    EventUartRx = 1 << 1,
    EventUsbRx = 1 << 2,
    EventUsbTx = 1 << 3,
    EventUsbClosed = 1 << 4,
    EventBaud = 1 << 5,
    EventUsbDisconnected = 1 << 6,
};

typedef struct {
    FuriHalSerialHandle* serial;
    FuriStreamBuffer* uart_rx;
    FuriThread* worker;
    FuriMessageQueue* commands;
    ViewPort* viewport;
    atomic_uint host_baud;
    atomic_uint fixed_baud;
    atomic_uint usb_port;
    atomic_uint usb_state;
    BridgeScreen screen;
    size_t baud_index;
    atomic_bool port_open;
    bool boot_held;
    bool boot_latched;
    bool enable_held;
} Bridge;

static void signal_worker(Bridge* bridge, uint32_t event) {
    furi_thread_flags_set(furi_thread_get_id(bridge->worker), event);
}

static void uart_rx_callback(
    FuriHalSerialHandle* serial,
    FuriHalSerialRxEvent event,
    size_t size,
    void* context) {
    Bridge* bridge = context;
    if(!(event & (FuriHalSerialRxEventData | FuriHalSerialRxEventIdle))) return;

    uint8_t data[CDC_DATA_SZ];
    while(size) {
        size_t count = furi_hal_serial_dma_rx(serial, data, MIN(size, sizeof(data)));
        if(!count) break;
        if(atomic_load(&bridge->port_open)) {
            furi_stream_buffer_send(bridge->uart_rx, data, count, 0);
        }
        size -= count;
    }
    signal_worker(bridge, EventUartRx);
}

static void usb_rx_callback(void* context) {
    signal_worker(context, EventUsbRx);
}

static void usb_tx_callback(void* context) {
    signal_worker(context, EventUsbTx);
}

static void usb_link_callback(void* context, CdcState state) {
    Bridge* bridge = context;
    if(state == CdcStateDisconnected) {
        atomic_store(&bridge->port_open, false);
        signal_worker(bridge, EventUsbClosed | EventUsbDisconnected);
    }
}

static void usb_control_callback(void* context, CdcCtrlLine lines) {
    Bridge* bridge = context;
    // DTR indicates an open serial port. BOOT and EN are controlled by the keypad.
    bool open = (lines & CdcCtrlLineDTR) != 0;
    bool was_open = atomic_exchange(&bridge->port_open, open);
    if(was_open && !open) {
        signal_worker(bridge, EventUsbClosed);
    }
}

static void usb_config_callback(void* context, struct usb_cdc_line_coding* config) {
    Bridge* bridge = context;
    if(config->dwDTERate >= 9600 && config->dwDTERate <= 921600) {
        atomic_store(&bridge->host_baud, config->dwDTERate);
        signal_worker(bridge, EventBaud);
    }
}

static CdcCallbacks usb_callbacks = {
    .tx_ep_callback = usb_tx_callback,
    .rx_ep_callback = usb_rx_callback,
    .state_callback = usb_link_callback,
    .ctrl_line_callback = usb_control_callback,
    .config_callback = usb_config_callback,
};

static int32_t bridge_worker(void* context) {
    Bridge* bridge = context;
    const uint8_t port = atomic_load(&bridge->usb_port);
    bool tx_pending = false;
    size_t previous_tx_size = 0;
    uint8_t data[CDC_DATA_SZ];
    const uint32_t event_mask =
        EventStop | EventUartRx | EventUsbRx | EventUsbTx | EventUsbClosed | EventBaud |
        EventUsbDisconnected;

    while(true) {
        uint32_t events = furi_thread_flags_wait(event_mask, FuriFlagWaitAny, FuriWaitForever);
        furi_check(!(events & FuriFlagError));
        if(events & EventStop) break;

        bool open = atomic_load(&bridge->port_open);
        if((events & EventUsbClosed) && !open) {
            furi_stream_buffer_reset(bridge->uart_rx);
        }
        if(events & EventBaud) {
            unsigned fixed = atomic_load(&bridge->fixed_baud);
            unsigned baud = fixed ? fixed : atomic_load(&bridge->host_baud);
            furi_hal_serial_set_br(bridge->serial, baud);
        }
        if(events & EventUsbRx) {
            int32_t count = furi_hal_cdc_receive(port, data, sizeof(data));
            if(count > 0 && open) furi_hal_serial_tx(bridge->serial, data, count);
        }
        if(events & (EventUsbTx | EventUsbDisconnected)) tx_pending = false;
        if(events & EventUsbDisconnected) previous_tx_size = 0;
        if(open && !tx_pending) {
            size_t count = furi_stream_buffer_receive(bridge->uart_rx, data, sizeof(data), 0);
            // A short packet terminates the USB transfer when the last packet filled the endpoint.
            if(count || previous_tx_size == sizeof(data)) {
                tx_pending = true;
                furi_hal_cdc_send(port, data, count);
                previous_tx_size = count;
            }
        }
    }

    return 0;
}

static void draw_title(Canvas* canvas, const char* title) {
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, title);
    canvas_set_font(canvas, FontSecondary);
}

static void draw_bridge(Canvas* canvas, void* context) {
    Bridge* bridge = context;
    canvas_clear(canvas);

    if(bridge->screen == ScreenPinout) {
        draw_title(canvas, "Flipper to ESP32");
        canvas_draw_str(canvas, 2, 19, "13 TX > RX   14 RX < TX");
        canvas_draw_str(canvas, 2, 28, "8 / 11 / 18 > GND");
        canvas_draw_str(canvas, 2, 37, "2 PA7 > BOOT   3 PA6 > EN");
        canvas_draw_str(canvas, 2, 46, "1: 5V   9: 3.3V (pick one)");
        canvas_draw_str(canvas, 2, 55, "Signals: 3.3V");
        canvas_draw_str(canvas, 80, 63, "BACK");
    } else if(bridge->screen == ScreenSettings) {
        draw_title(canvas, "UART Settings");
        char line[32];
        unsigned fixed = baud_rates[bridge->baud_index];
        if(fixed) {
            snprintf(line, sizeof(line), "Baud: %u fixed", fixed);
        } else {
            snprintf(line, sizeof(line), "Baud: Follow USB host");
        }
        canvas_draw_str(canvas, 2, 23, line);
        canvas_draw_str(canvas, 2, 34, "LEFT / RIGHT: Change baud");
        BridgeUsbState usb_state = atomic_load(&bridge->usb_state);
        if(usb_state == UsbReady) {
            const bool second_port = atomic_load(&bridge->usb_port) == 1;
            canvas_draw_str(canvas, 2, 46, second_port ? "USB: Port 1 (second)" : "USB: Port 0 (CLI)");
            canvas_draw_str(canvas, 2, 59, "OK: Switch USB port   BACK");
        } else {
            const char* status =
                usb_state == UsbLocked ? "USB locked by another app" : "USB is in another mode";
            canvas_draw_str(canvas, 2, 46, status);
            canvas_draw_str(canvas, 2, 59, "OK: Retry USB   BACK");
        }
    } else {
        draw_title(canvas, "ESP32 UART Bridge");
        canvas_draw_str(canvas, 2, 22, "LEFT: BOOT   OK: Latch");
        canvas_draw_str(canvas, 2, 33, "Hold RIGHT: RESET / EN");
        const bool boot_low = bridge->boot_held || bridge->boot_latched;
        canvas_draw_str(canvas, 2, 45, boot_low ? "BOOT low" : "BOOT released");
        canvas_draw_str(canvas, 68, 45, bridge->enable_held ? "EN low" : "EN released");
        canvas_draw_str(canvas, 2, 60, "UP: Settings  DOWN: Pins");
    }
}

static void queue_command(Bridge* bridge, BridgeCommand command) {
    furi_message_queue_put(bridge->commands, &command, 0);
}

static void bridge_input(InputEvent* event, void* context) {
    Bridge* bridge = context;
    bool held = event->type == InputTypePress;
    bool released = event->type == InputTypeRelease;
    bool tapped = event->type == InputTypeShort;

    if(bridge->screen == ScreenSettings) {
        if(tapped && (event->key == InputKeyLeft || event->key == InputKeyRight)) {
            size_t count = COUNT_OF(baud_rates);
            size_t step = event->key == InputKeyRight ? 1 : count - 1;
            bridge->baud_index = (bridge->baud_index + step) % count;
            atomic_store(&bridge->fixed_baud, baud_rates[bridge->baud_index]);
            if(atomic_load(&bridge->usb_state) == UsbReady) signal_worker(bridge, EventBaud);
        } else if(tapped && event->key == InputKeyOk) {
            queue_command(bridge, CommandUsb);
        } else if(tapped && event->key == InputKeyBack) {
            bridge->screen = ScreenBridge;
        }
    } else if(bridge->screen == ScreenPinout) {
        if(tapped && event->key == InputKeyBack) bridge->screen = ScreenBridge;
    } else if(event->key == InputKeyLeft && (held || released)) {
        bridge->boot_held = held;
        furi_hal_gpio_write(boot_pin, !(bridge->boot_held || bridge->boot_latched));
    } else if(event->key == InputKeyOk && tapped) {
        bridge->boot_latched = !bridge->boot_latched;
        furi_hal_gpio_write(boot_pin, !(bridge->boot_held || bridge->boot_latched));
    } else if(event->key == InputKeyRight && (held || released)) {
        bridge->enable_held = held;
        furi_hal_gpio_write(enable_pin, !held);
    } else if(tapped && event->key == InputKeyBack) {
        queue_command(bridge, CommandExit);
    } else if(tapped && !bridge->boot_held && !bridge->enable_held) {
        if(event->key == InputKeyUp) bridge->screen = ScreenSettings;
        if(event->key == InputKeyDown) bridge->screen = ScreenPinout;
    }
    view_port_update(bridge->viewport);
}

static void start_bridge(Bridge* bridge) {
    uint8_t port = atomic_load(&bridge->usb_port);
    atomic_store(&bridge->port_open, false);
    atomic_store(&bridge->host_baud, DEFAULT_BAUD);
    furi_thread_start(bridge->worker);
    furi_hal_serial_dma_rx_start(bridge->serial, uart_rx_callback, bridge, false);
    furi_hal_cdc_set_callbacks(port, &usb_callbacks, bridge);
    signal_worker(bridge, EventBaud);
}

static void stop_bridge(Bridge* bridge) {
    furi_hal_serial_dma_rx_stop(bridge->serial);
    furi_hal_cdc_set_callbacks(atomic_load(&bridge->usb_port), NULL, NULL);
    signal_worker(bridge, EventStop);
    furi_thread_join(bridge->worker);
    furi_stream_buffer_reset(bridge->uart_rx);
}

static BridgeUsbState connect_usb(Bridge* bridge, FuriHalUsbInterface** previous_usb) {
    if(furi_hal_usb_is_locked()) return UsbLocked;

    FuriHalUsbInterface* mode = furi_hal_usb_get_config();
    if(mode && mode != &usb_cdc_single && mode != &usb_cdc_dual) return UsbOtherMode;

    if(!furi_hal_usb_set_config(&usb_cdc_dual, NULL)) return UsbLocked;
    furi_hal_usb_enable();
    *previous_usb = mode;
    start_bridge(bridge);
    return UsbReady;
}

static bool switch_port(Bridge* bridge, CliVcp* cli, bool restore_cli) {
    if(furi_hal_usb_is_locked()) return false;

    uint8_t old_port = atomic_load(&bridge->usb_port);
    uint8_t new_port = 1 - old_port;
    stop_bridge(bridge);
    if(new_port == 0) cli_vcp_disable(cli);
    if(new_port == 1 && restore_cli) cli_vcp_enable(cli);

    bool switched = furi_hal_usb_set_config(new_port ? &usb_cdc_dual : &usb_cdc_single, NULL);
    if(switched) {
        atomic_store(&bridge->usb_port, new_port);
    } else if(restore_cli) {
        if(old_port == 1) {
            cli_vcp_enable(cli);
        } else {
            cli_vcp_disable(cli);
        }
    }
    start_bridge(bridge);
    return switched;
}

static void show_error(const char* message) {
    DialogsApp* dialogs = furi_record_open(RECORD_DIALOGS);
    DialogMessage* dialog = dialog_message_alloc();
    dialog_message_set_header(dialog, "ESP32 UART Bridge", 64, 1, AlignCenter, AlignTop);
    dialog_message_set_text(dialog, message, 64, 31, AlignCenter, AlignCenter);
    dialog_message_set_buttons(dialog, NULL, "OK", NULL);
    dialog_message_show(dialogs, dialog);
    dialog_message_free(dialog);
    furi_record_close(RECORD_DIALOGS);
}

int32_t esp32_uart_bridge_app(void* context) {
    UNUSED(context);
    FuriHalUsbInterface* previous_usb = NULL;
    Bridge bridge = {0};
    bridge.serial = furi_hal_serial_control_acquire(FuriHalSerialIdUsart);
    if(!bridge.serial) {
        show_error("USART is in use");
        return 0;
    }
    CliVcp* cli = furi_record_open(RECORD_CLI_VCP);
    atomic_init(&bridge.host_baud, DEFAULT_BAUD);
    atomic_init(&bridge.fixed_baud, 0);
    atomic_init(&bridge.usb_port, 1);
    atomic_init(&bridge.usb_state, UsbOtherMode);
    atomic_init(&bridge.port_open, false);
    bridge.uart_rx = furi_stream_buffer_alloc(RX_BUFFER_SIZE, 1);
    bridge.worker = furi_thread_alloc_ex("ESP32Bridge", 1024, bridge_worker, &bridge);
    bridge.commands = furi_message_queue_alloc(2, sizeof(BridgeCommand));
    bridge.viewport = view_port_alloc();

    furi_hal_gpio_write(boot_pin, true);
    furi_hal_gpio_write(enable_pin, true);
    furi_hal_gpio_init_simple(boot_pin, GpioModeOutputOpenDrain);
    furi_hal_gpio_init_simple(enable_pin, GpioModeOutputOpenDrain);
    furi_hal_serial_init(bridge.serial, DEFAULT_BAUD);
    atomic_store(&bridge.usb_state, connect_usb(&bridge, &previous_usb));

    Gui* gui = furi_record_open(RECORD_GUI);
    view_port_draw_callback_set(bridge.viewport, draw_bridge, &bridge);
    view_port_input_callback_set(bridge.viewport, bridge_input, &bridge);
    gui_add_view_port(gui, bridge.viewport, GuiLayerFullscreen);
    while(true) {
        BridgeCommand command;
        furi_message_queue_get(bridge.commands, &command, FuriWaitForever);
        if(command == CommandExit) break;
        if(atomic_load(&bridge.usb_state) != UsbReady) {
            atomic_store(&bridge.usb_state, connect_usb(&bridge, &previous_usb));
        } else if(!switch_port(&bridge, cli, previous_usb != NULL)) {
            show_error("USB is locked");
        }
        view_port_update(bridge.viewport);
    }
    gui_remove_view_port(gui, bridge.viewport);
    furi_record_close(RECORD_GUI);

    furi_hal_gpio_write(boot_pin, true);
    furi_hal_gpio_write(enable_pin, true);
    furi_hal_gpio_init_simple(boot_pin, GpioModeAnalog);
    furi_hal_gpio_init_simple(enable_pin, GpioModeAnalog);
    bool usb_restored = true;
    if(atomic_load(&bridge.usb_state) == UsbReady) {
        stop_bridge(&bridge);
        if(atomic_load(&bridge.usb_port) == 0 && previous_usb) cli_vcp_enable(cli);
        usb_restored = furi_hal_usb_set_config(previous_usb, NULL);
    }
    furi_record_close(RECORD_CLI_VCP);
    furi_hal_serial_deinit(bridge.serial);
    furi_hal_serial_control_release(bridge.serial);
    furi_thread_free(bridge.worker);
    furi_stream_buffer_free(bridge.uart_rx);
    furi_message_queue_free(bridge.commands);
    view_port_free(bridge.viewport);
    if(!usb_restored) show_error("USB mode still in use");
    return 0;
}
