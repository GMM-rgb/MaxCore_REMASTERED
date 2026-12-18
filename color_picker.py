"""
Screen Color Picker
-------------------
F8: enter screen-pixel selection mode.
Esc: cancel selection mode.
Click: capture the pixel under the cursor.

Install:
    py -m pip install mss pynput

Run:
    py color_picker.py
"""

import ctypes
import sys
import tkinter as tk
from tkinter import ttk
from queue import Empty, Queue
from typing import Callable, cast

import mss
from pynput import keyboard


HOTKEY = "<f8>"
CANCEL_KEY = "<esc>"


def enable_windows_dpi_awareness() -> None:
    """Make Tk coordinates and MSS capture coordinates use physical pixels."""
    if sys.platform != "win32":
        return

    try:
        # PER_MONITOR_AWARE_V2. Must be called before creating the Tk root.
        ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    except (AttributeError, OSError):
        try:
            # Fallback for older Windows versions.
            ctypes.windll.shcore.SetProcessDpiAwareness(2)
        except (AttributeError, OSError):
            pass


def set_window_attribute(
    window: tk.Toplevel,
    option: str,
    value: bool | float,
) -> None:
    """Work around Tkinter's partially-Unknown Wm.attributes overload."""
    setter = cast(
        Callable[[str, bool | float], object],
        getattr(window, "attributes"),
    )
    setter(option, value)


def raise_window(window: tk.Toplevel) -> None:
    """Raise a window without exposing Tkinter's partially-Unknown overload."""
    raiser = cast(Callable[[], object], getattr(window, "lift"))
    raiser()


class ScreenColorPicker:
    def __init__(self, root: tk.Tk) -> None:
        self.root: tk.Tk = root
        self.events: Queue[str] = Queue()
        self.selecting: bool = False
        self.overlay: tk.Toplevel | None = None
        self.listener: keyboard.GlobalHotKeys | None = None
        self.history: list[str] = []

        self.hex_var: tk.StringVar = tk.StringVar(value="#815532")
        self.rgb_var: tk.StringVar = tk.StringVar(value="129, 85, 50")

        self.swatch: tk.Frame
        self.hex_entry: tk.Entry
        self.rgb_entry: tk.Entry
        self.status: tk.Label
        self.history_list: tk.Listbox

        self.root.title("Screen Color Picker")
        self.root.geometry("460x420")
        self.root.minsize(420, 390)
        self.root.configure(bg="#17191f")

        self._build_ui()
        self._start_hotkey_listener()
        self._poll_events()
        self.root.protocol("WM_DELETE_WINDOW", self.close)

    def _build_ui(self) -> None:
        style = ttk.Style()
        style.theme_use("clam")
        style.configure(
            "Picker.TButton",
            font=("Segoe UI", 10, "bold"),
            padding=(12, 9),
            background="#343946",
            foreground="#ffffff",
            borderwidth=0,
        )
        style.map("Picker.TButton", background=[("active", "#485064")])

        header = tk.Frame(self.root, bg="#17191f")
        header.pack(fill="x", padx=22, pady=(20, 8))

        tk.Label(
            header,
            text="SCREEN COLOR PICKER",
            bg="#17191f",
            fg="#f2f3f7",
            font=("Segoe UI", 15, "bold"),
        ).pack(anchor="w")

        tk.Label(
            header,
            text="Press F8, then click any pixel on your screen.",
            bg="#17191f",
            fg="#aab0bf",
            font=("Segoe UI", 9),
        ).pack(anchor="w", pady=(4, 0))

        self.swatch = tk.Frame(
            self.root,
            bg="#815532",
            height=116,
            highlightthickness=1,
            highlightbackground="#454956",
        )
        self.swatch.pack(fill="x", padx=22, pady=(14, 14))
        self.swatch.pack_propagate(False)

        # Read-only Entry widgets allow users to select and Ctrl+C the values.
        self.hex_entry = tk.Entry(
            self.swatch,
            textvariable=self.hex_var,
            state="readonly",
            readonlybackground="#815532",
            fg="white",
            justify="center",
            relief="flat",
            bd=0,
            font=("Consolas", 25, "bold"),
            selectbackground="#d8d8d8",
            selectforeground="#17191f",
            takefocus=True,
        )
        self.hex_entry.place(
            relx=0.5, rely=0.40, anchor="center", width=220
        )

        self.rgb_entry = tk.Entry(
            self.swatch,
            textvariable=self.rgb_var,
            state="readonly",
            readonlybackground="#815532",
            fg="white",
            justify="center",
            relief="flat",
            bd=0,
            font=("Consolas", 10),
            selectbackground="#d8d8d8",
            selectforeground="#17191f",
            takefocus=True,
        )
        self.rgb_entry.place(
            relx=0.5, rely=0.76, anchor="center", width=220
        )

        actions = tk.Frame(self.root, bg="#17191f")
        actions.pack(fill="x", padx=22)

        ttk.Button(
            actions,
            text="Pick color  ·  F8",
            style="Picker.TButton",
            command=self.begin_selection,
        ).pack(side="left")

        ttk.Button(
            actions,
            text="Copy HEX",
            style="Picker.TButton",
            command=self.copy_hex,
        ).pack(side="right")

        self.status = tk.Label(
            self.root,
            text="Ready · F8 to select a screen pixel",
            bg="#17191f",
            fg="#8fca9b",
            font=("Segoe UI", 9),
        )
        self.status.pack(anchor="w", padx=24, pady=(13, 8))

        tk.Label(
            self.root,
            text="RECENT COLORS",
            bg="#17191f",
            fg="#aab0bf",
            font=("Segoe UI", 8, "bold"),
        ).pack(anchor="w", padx=24)

        self.history_list = tk.Listbox(
            self.root,
            height=5,
            bg="#222630",
            fg="#e6e8ee",
            selectbackground="#414b61",
            relief="flat",
            highlightthickness=0,
            font=("Consolas", 9),
        )
        self.history_list.pack(
            fill="both", expand=True, padx=22, pady=(5, 18)
        )

    def _start_hotkey_listener(self) -> None:
        def on_pick() -> None:
            self.events.put("pick")

        def on_cancel() -> None:
            self.events.put("cancel")

        self.listener = keyboard.GlobalHotKeys(
            {
                HOTKEY: on_pick,
                CANCEL_KEY: on_cancel,
            }
        )
        self.listener.start()

    def _poll_events(self) -> None:
        try:
            while True:
                event = self.events.get_nowait()
                if event == "pick":
                    self.begin_selection()
                elif event == "cancel" and self.selecting:
                    self.cancel_selection()
        except Empty:
            pass

        self.root.after(30, self._poll_events)

    def begin_selection(self) -> None:
        if self.selecting:
            return

        self.selecting = True
        self.status.config(
            text="SELECTING · Click a pixel anywhere, or press Esc to cancel",
            fg="#f0c674",
        )

        # Use MSS's virtual-desktop bounds, which include all connected
        # displays and can have a negative origin for monitors to the left.
        with mss.mss() as screen:
            bounds = screen.monitors[0]

        left = int(bounds["left"])
        top = int(bounds["top"])
        width = int(bounds["width"])
        height = int(bounds["height"])

        overlay = tk.Toplevel(self.root)
        self.overlay = overlay
        overlay.withdraw()
        overlay.overrideredirect(True)
        set_window_attribute(overlay, "-topmost", True)
        overlay.geometry(f"{width}x{height}{left:+d}{top:+d}")
        overlay.configure(bg="#111111")

        try:
            set_window_attribute(overlay, "-alpha", 0.18)
        except tk.TclError:
            pass

        canvas = tk.Canvas(
            overlay,
            bg="#111111",
            highlightthickness=0,
            cursor="crosshair",
        )
        canvas.pack(fill="both", expand=True)
        canvas.create_text(
            width // 2,
            42,
            text="CLICK A PIXEL TO CAPTURE ITS COLOR  ·  ESC TO CANCEL",
            fill="white",
            font=("Segoe UI", 14, "bold"),
        )

        overlay.bind("<Button-1>", self._on_screen_click)
        overlay.bind("<Escape>", lambda _event: self.cancel_selection())

        overlay.deiconify()
        raise_window(overlay)
        overlay.focus_force()

    def _on_screen_click(self, event: tk.Event) -> None:
        x = int(event.x_root)
        y = int(event.y_root)
        self._remove_overlay()

        # Let Windows finish removing the overlay before sampling the pixel.
        self.root.after(120, lambda: self._capture_pixel(x, y))

    def _capture_pixel(self, x: int, y: int) -> None:
        try:
            with mss.mss() as screen:
                pixel = screen.grab(
                    {"left": x, "top": y, "width": 1, "height": 1}
                )
                red, green, blue = pixel.pixel(0, 0)[:3]

            self.show_color(red, green, blue)
        except Exception as exc:
            self.status.config(
                text=f"Capture failed: {exc}",
                fg="#ed8b8b",
            )
            print(f"[Color Picker] Capture failed: {exc}")

    def show_color(self, red: int, green: int, blue: int) -> None:
        hex_value = f"#{red:02X}{green:02X}{blue:02X}"
        rgb_value = f"{red}, {green}, {blue}"

        self.swatch.configure(bg=hex_value)
        self.hex_var.set(hex_value)
        self.rgb_var.set(rgb_value)

        # Match the readonly Entry backgrounds to the current color.
        self.hex_entry.configure(readonlybackground=hex_value)
        self.rgb_entry.configure(readonlybackground=hex_value)

        self.status.config(
            text="Captured · Select either value or press F8 to pick again",
            fg="#8fca9b",
        )

        entry = f"{hex_value}    RGB({rgb_value})"
        self.history.insert(0, entry)
        self.history = self.history[:10]

        self.history_list.delete(0, tk.END)
        for item in self.history:
            self.history_list.insert(tk.END, item)

        print(f"[Color Picker] HEX: {hex_value} | RGB: {rgb_value}")

    def copy_hex(self) -> None:
        value = self.hex_var.get()
        self.root.clipboard_clear()
        self.root.clipboard_append(value)
        self.status.config(
            text=f"Copied {value} to clipboard",
            fg="#8fca9b",
        )

    def _remove_overlay(self) -> None:
        self.selecting = False

        if self.overlay is not None:
            try:
                self.overlay.destroy()
            except tk.TclError:
                pass
            self.overlay = None

    def cancel_selection(self) -> None:
        self._remove_overlay()
        self.status.config(
            text="Selection cancelled · F8 to try again",
            fg="#aab0bf",
        )

    def close(self) -> None:
        self._remove_overlay()

        if self.listener is not None:
            self.listener.stop()

        self.root.destroy()


if __name__ == "__main__":
    enable_windows_dpi_awareness()
    window = tk.Tk()
    app = ScreenColorPicker(root=window)
    window.mainloop()
