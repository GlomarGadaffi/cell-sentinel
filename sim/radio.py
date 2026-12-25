# SPDX-License-Identifier: AGPL-3.0-or-later
"""What one node's receiver sees: relative signal level, fading, its crystal and its tuner residual.

Levels are relative dB, as the scanner's signal_db is (scan.c:125-131), not dBm. The path loss, shadowing,
antenna pattern, fading and crystal figures are all assumed; none was measured.
"""
import math
import random

NOISE_DB = -70.0
RX_GAIN = 40                    # apps/cell_scan/main/app_main.c:199
PATH_EXPONENT = 3.5
MIN_DISTANCE_M = 30.0
SHADOW_SD_DB = 7.0
SLOW_SD_DB = 1.5
SLOW_TAU_MS = 1800000.0
FAST_SD_DB = 1.2
DEEP_FADE_P = 0.02
TUNER_RESIDUAL_HZ = 730.0       # components/common/esp_sdr/include/esp_sdr/esp_sdr.h:66-68
DAY_MS = 86400000.0


def shadow_db(seed, node, cell, t_ms):
    key = f"{seed}/shadow/{node.node_id}/{node.epoch(t_ms)}/{cell.site or cell.uid}"
    return random.Random(key).gauss(0.0, SHADOW_SD_DB)


def path_db(node, cell, t_ms):
    nx, ny = node.position(t_ms)
    cx, cy = cell.position(t_ms)
    loss = 10.0 * PATH_EXPONENT * math.log10(max(math.hypot(nx - cx, ny - cy), MIN_DISTANCE_M))
    if cell.azimuth_deg is not None:
        off = (math.degrees(math.atan2(ny - cy, nx - cx)) - cell.azimuth_deg + 180.0) % 360.0 - 180.0
        loss += min(12.0 * (off / 65.0) ** 2, 30.0)
    return loss


def mean_level_db(seed, node, cell, t_ms):
    """The level without time variation."""
    return cell.eirp_db - path_db(node, cell, t_ms) + shadow_db(seed, node, cell, t_ms)


class Receiver:
    def __init__(self, seed, node):
        self.seed = seed
        self.node = node
        rng = random.Random(f"{seed}/receiver/{node.node_id}")
        self.noise_db = NOISE_DB + rng.uniform(-2.0, 2.0)
        self.k0 = rng.uniform(-12000.0, 12000.0)            # boards are about 10 ppm off (scan.h:39)
        self.diurnal_ppb = rng.uniform(100.0, 400.0)
        self.diurnal_phase = rng.uniform(0.0, 2.0 * math.pi)
        self.wander_ppb = rng.uniform(20.0, 80.0)
        self.wander_phase = rng.uniform(0.0, 2.0 * math.pi)
        # The stored value was measured once, at the start, with some error.
        self.corr_ppb = int(round(self.xtal_ppb(0) + rng.gauss(0.0, 50.0)))
        self._residual = {}
        self._links = {}

    def xtal_ppb(self, t_ms):
        """The crystal correction the board needs at t_ms."""
        day = math.sin(2.0 * math.pi * t_ms / DAY_MS + self.diurnal_phase)
        week = math.sin(2.0 * math.pi * t_ms / (5.3 * DAY_MS) + self.wander_phase)
        return self.k0 + self.diurnal_ppb * day + self.wander_ppb * week

    def residual_hz(self, freq_khz):
        if freq_khz not in self._residual:
            rng = random.Random(f"{self.seed}/residual/{self.node.node_id}/{freq_khz}")
            self._residual[freq_khz] = rng.uniform(-TUNER_RESIDUAL_HZ, TUNER_RESIDUAL_HZ)
        return self._residual[freq_khz]

    def power_db(self, cell, t_ms):
        """One visit's level. Each link draws from its own stream, so adding a cell disturbs no other."""
        link = self._links.get(cell.uid)
        if link is None:
            rng = random.Random(f"{self.seed}/fade/{self.node.node_id}/{cell.uid}")
            link = self._links[cell.uid] = [rng, t_ms, rng.gauss(0.0, SLOW_SD_DB), None, None]
        rng, last_ms, slow = link[0], link[1], link[2]
        keep = math.exp(-max(t_ms - last_ms, 0) / SLOW_TAU_MS)
        slow = keep * slow + math.sqrt(max(1.0 - keep * keep, 0.0)) * rng.gauss(0.0, SLOW_SD_DB)
        link[1], link[2] = t_ms, slow
        epoch = self.node.epoch(t_ms)
        if cell.path_to is not None:
            mean = mean_level_db(self.seed, self.node, cell, t_ms)
        else:
            if link[3] != epoch:
                link[3], link[4] = epoch, mean_level_db(self.seed, self.node, cell, t_ms)
            mean = link[4]
        fade = rng.gauss(0.0, FAST_SD_DB)
        if rng.random() < DEEP_FADE_P:
            fade -= rng.uniform(6.0, 15.0)
        return mean + slow + fade
