import math
import os
import socket
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
import mss
import numpy as np

# Streams screen colours to the ESP over UDP. It never changes the ESP mode.
# Turn on "Screen Switch" in the website (or hold D2) to follow these colours.

UDP_PORT = 4210
TARGET_FPS = 60

# Time constants in seconds (independent of frame rate). Lower = faster.
COLOR_TAU = 0.045
BRIGHTNESS_TAU = 0.09

SATURATION_BOOST = 1.4
GAMMA = 1.6
MIN_BRIGHTNESS = 12

CACHE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "esp_ip.cache")


def load_cached_ip():
    try:
        if os.path.exists(CACHE_FILE):
            with open(CACHE_FILE, "r", encoding="utf-8") as f:
                ip = f.read().strip()
                if ip:
                    return ip
    except OSError:
        pass
    return None


def save_cached_ip(ip):
    try:
        with open(CACHE_FILE, "w", encoding="utf-8") as f:
            f.write(ip)
    except OSError:
        pass


def get_all_local_ips():
    ips = set()
    try:
        hostname = socket.gethostname()
        for info in socket.getaddrinfo(hostname, None, socket.AF_INET):
            ip = info[4][0]
            if not ip.startswith("127.") and not ip.startswith("169.254."):
                ips.add(ip)
    except OSError:
        pass

    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        ips.add(s.getsockname()[0])
        s.close()
    except OSError:
        pass

    return list(ips)


def probe_ip(ip):
    if not ip:
        return None
    try:
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.settimeout(0.15)
        u.sendto(b"DISCOVER", (ip, UDP_PORT))
        data, _ = u.recvfrom(32)
        u.close()
        if data.startswith(b"RGB_OK"):
            return ip
    except OSError:
        pass

    try:
        t = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        t.settimeout(0.15)
        ok = (t.connect_ex((ip, 80)) == 0)
        t.close()
        if ok:
            return ip
    except OSError:
        pass
    return None


def find_esp_auto():
    cached = load_cached_ip()
    if cached and probe_ip(cached):
        return cached

    if probe_ip("192.168.4.1"):
        save_cached_ip("192.168.4.1")
        return "192.168.4.1"

    try:
        mdns_ip = socket.gethostbyname("rgbled.local")
        if probe_ip(mdns_ip):
            save_cached_ip(mdns_ip)
            return mdns_ip
    except socket.gaierror:
        pass

    local_ips = get_all_local_ips()
    prefixes = {".".join(ip.split(".")[:3]) for ip in local_ips}

    for prefix in prefixes:
        try:
            bcast = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            bcast.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            bcast.settimeout(0.2)
            bcast.sendto(b"DISCOVER", (f"{prefix}.255", UDP_PORT))
            data, addr = bcast.recvfrom(32)
            bcast.close()
            if data.startswith(b"RGB_OK"):
                save_cached_ip(addr[0])
                return addr[0]
        except OSError:
            pass

    candidates = [
        f"{prefix}.{i}"
        for prefix in prefixes
        for i in range(1, 255)
        if f"{prefix}.{i}" not in local_ips
    ]

    if not candidates:
        return None

    with ThreadPoolExecutor(max_workers=80) as pool:
        futures = {pool.submit(probe_ip, ip): ip for ip in candidates}
        for future in as_completed(futures):
            result = future.result()
            if result:
                pool.shutdown(wait=False, cancel_futures=True)
                save_cached_ip(result)
                return result

    return None


def extract_vibrant_rgb(bgr_img):
    pixels = bgr_img.reshape(-1, 3)[:, ::-1].astype(np.float32)
    saturation = pixels.max(axis=1) - pixels.min(axis=1)
    weights = (saturation ** 2) + 1.0

    weighted_rgb = np.average(pixels, axis=0, weights=weights)
    gray = weighted_rgb.mean()
    boosted_rgb = np.clip(gray + SATURATION_BOOST * (weighted_rgb - gray), 0.0, 255.0)
    return 255.0 * ((boosted_rgb / 255.0) ** GAMMA)


def set_windows_timer_resolution(enable):
    """Windows sleeps in ~15 ms steps by default, which makes 60 FPS jittery."""
    try:
        import ctypes
        if enable:
            ctypes.windll.winmm.timeBeginPeriod(1)
        else:
            ctypes.windll.winmm.timeEndPeriod(1)
    except Exception:
        pass


def start_health_monitor(state, stop_event):
    """Checks the ESP every 5 s in the background so the stream never stalls."""
    def worker():
        while not stop_event.wait(5.0):
            if not probe_ip(state["ip"]):
                new_ip = find_esp_auto()
                if new_ip:
                    state["ip"] = new_ip

    t = threading.Thread(target=worker, daemon=True)
    t.start()
    return t


def main():
    esp_ip = None
    while not esp_ip:
        esp_ip = find_esp_auto()
        if not esp_ip:
            time.sleep(1.0)

    state = {"ip": esp_ip}
    stop_event = threading.Event()
    start_health_monitor(state, stop_event)
    set_windows_timer_resolution(True)

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    curr_rgb = np.zeros(3, dtype=np.float64)
    curr_brightness = float(MIN_BRIGHTNESS)
    first_frame = True

    frame_time = 1.0 / TARGET_FPS
    next_tick = time.perf_counter()
    last_time = next_tick

    with mss.MSS() as sct:
        monitor = sct.monitors[1]

        try:
            while True:
                try:
                    # Subsample every 16th pixel so 60 FPS capture uses minimal CPU
                    frame = np.asarray(sct.grab(monitor))[::16, ::16, :3]
                    target_rgb = extract_vibrant_rgb(frame)

                    raw_mean_bgr = frame.mean(axis=(0, 1))
                    target_luma = (
                        0.299 * raw_mean_bgr[2]
                        + 0.587 * raw_mean_bgr[1]
                        + 0.114 * raw_mean_bgr[0]
                    )
                    target_luma = max(float(MIN_BRIGHTNESS), min(255.0, float(target_luma)))

                    now = time.perf_counter()
                    dt = min(now - last_time, 0.1)
                    last_time = now

                    if first_frame:
                        curr_rgb = target_rgb.astype(np.float64)
                        curr_brightness = target_luma
                        first_frame = False
                    else:
                        a_color = 1.0 - math.exp(-dt / COLOR_TAU)
                        a_bright = 1.0 - math.exp(-dt / BRIGHTNESS_TAU)
                        curr_rgb += a_color * (target_rgb - curr_rgb)
                        curr_brightness += a_bright * (target_luma - curr_brightness)

                    r, g, b = np.clip(np.round(curr_rgb), 0, 255).astype(np.uint8)
                    brightness = int(round(curr_brightness))

                    sock.sendto(bytes([int(r), int(g), int(b), brightness]), (state["ip"], UDP_PORT))

                    # Precise pacing: sleep most of the gap, spin the last ~2 ms
                    next_tick += frame_time
                    delay = next_tick - time.perf_counter()
                    if delay > 0.002:
                        time.sleep(delay - 0.002)
                    while time.perf_counter() < next_tick:
                        pass
                    if delay < -frame_time:
                        next_tick = time.perf_counter()   # fell behind: resync

                except KeyboardInterrupt:
                    break
                except OSError:
                    time.sleep(frame_time)
        finally:
            stop_event.set()
            set_windows_timer_resolution(False)
            sock.close()


if __name__ == "__main__":
    main()
