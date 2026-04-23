# Oya — Modular Open-Source Weather Station

> *Oya — Yoruba Orisha of wind, storms, and lightning. She who controls the boundaries.*

## Project Vision

A modular, solar-powered, 3D-printed weather station built on ESP32 and ESPHome, designed for Home Assistant integration. Each module is an independent unit that can be built, tested, and refined in isolation before joining the mesh.

**Design principles:**

- **Modular by default.** Each sensor function is a standalone unit with its own power, compute, and wireless. Build one, get it working, move on.
- **Local-first.** No cloud dependencies. All data flows over ESP-NOW to a gateway, then into Home Assistant via ESPHome's native API.
- **Printable.** All enclosures and mechanical parts are 3D printable. Designed for ASA (production) with PLA/ABS acceptable for prototyping.
- **Calibratable.** Every sensor module includes a documented calibration procedure. Not just "multiply by magic constant."
- **Power-autonomous.** Solar + LiPo on every outdoor module, with deep sleep architecture for multi-month battery life.

---

## Architecture

```
┌──────────────┐     ┌──────────────┐     ┌──────────────┐
│  WIND MODULE │     │  RAIN MODULE │     │  ENV MODULE  │
│              │     │              │     │              │
│  Anemometer  │     │ Tipping      │     │  BME280      │
│  (hall eff.) │     │ bucket       │     │  (radiation  │
│              │     │ (hall eff.)  │     │   shield)    │
│  Wind vane   │     │              │     │              │
│  (AS5600)    │     │              │     │              │
│              │     │              │     │              │
│  ESP32-S3    │     │  ESP32-S3    │     │  ESP32-S3    │
│  Solar+LiPo  │     │  Solar+LiPo  │     │  Solar+LiPo  │
└──────┬───────┘     └──────┬───────┘     └──────┬───────┘
       │ ESP-NOW            │ ESP-NOW            │ ESP-NOW
       │                    │                    │
       ▼                    ▼                    ▼
┌─────────────────────────────────────────────────────────┐
│                    GATEWAY MODULE                       │
│                                                         │
│  ESP32-S3 — Wi-Fi — ESPHome — Home Assistant            │
│  Mains/USB powered (indoors)                            │
│                                                         │
│  Receives ESP-NOW from all outdoor modules              │
│  Exposes all sensors as HA entities                     │
│  Optional: local display (e-ink or TFT)                 │
└─────────────────────────────────────────────────────────┘
```

### Why ESP-NOW?

- Peer-to-peer, no router dependency — outdoor modules never need Wi-Fi credentials
- Very low power — transmission completes in milliseconds vs seconds for Wi-Fi association
- Range: ~200m line of sight on ESP32, sufficient for residential properties
- Encryption supported (CCMP)
- Each outdoor module wakes from deep sleep, fires ESP-NOW packet, sleeps — total wake time <2 seconds

### Why ESP32-S3 specifically?

- ULP (Ultra Low Power) co-processor can count pulses (wind, rain) while main CPU sleeps
- Lower deep sleep current than original ESP32
- Better ADC than original ESP32 (though we're using AS5600/ADS1115 to avoid ADC issues anyway)

---

## Module Specifications

### Module 1: Wind (BUILD FIRST)

The most mechanically interesting module. Start here.

**Sensors:**

| Sensor | Function | Interface | Notes |
|--------|----------|-----------|-------|
| Hall effect (SS49E or similar) | Wind speed via cup anemometer | GPIO pulse counting | No contact wear, better resolution than reed switch |
| AS5600 | Wind direction via vane | I2C (12-bit, 0-360°) | Continuous rotation, no dead zones, no resistor calibration |

**Mechanical:**

- 3-cup anemometer rotor with embedded magnet
- Wind vane with diametric magnet over AS5600
- Both mounted on a single mast assembly
- Bearings: 608ZZ (standard skate bearing) or brass bushings

**Compute:**

- ESP32-S3 DevKit or custom board
- ULP programmed to count anemometer pulses during deep sleep
- Main CPU wakes every N seconds, reads ULP pulse count + AS5600 direction, transmits via ESP-NOW
- Deep sleep current target: <20µA (excluding ULP counting)

**Power:**

- 6V/2W mini solar panel
- TP4056-based LiPo charge controller (or dedicated solar MPPT board)
- 3.7V 18650 LiPo cell (or 2x in parallel for longer autonomy)
- Voltage divider on ADC for battery monitoring
- Target: indefinite operation with ≥3 hours sunlight/day

**Calibration:**

- Anemometer factor: mount on car roof, drive at known speed (GPS-verified), record pulse frequency. Derive m/s per Hz.
- Wind direction: align vane to known compass bearing, read AS5600 raw value, set offset in firmware.

**3D Printed Parts:**

- Cup rotor (3 cups + hub + magnet pocket)
- Vane blade + counterweight + magnet holder
- Bearing housings (top and bottom)
- Main mast collar / junction box
- All parts: ASA for production, PLA/ABS for prototyping
- Design for print-in-place where possible, minimise supports

**ESPHome pseudo-config:**

```yaml
esphome:
  name: oya-wind
  platform: ESP32
  board: esp32-s3-devkitc-1

# ESP-NOW component (custom or via external_components)
# Transmits readings to gateway MAC address

sensor:
  - platform: pulse_counter
    pin: GPIO4
    name: "Wind Speed Raw"
    unit_of_measurement: "m/s"
    update_interval: 10s
    filters:
      - multiply: 0.0XXX  # calibration factor: m/s per pulse/min

  - platform: as5600
    name: "Wind Direction"
    update_interval: 10s
    # offset configured via calibration

  # Battery voltage via ADC or ADS1115
  - platform: adc
    pin: GPIO1
    name: "Battery Voltage"
    attenuation: 11db
    filters:
      - multiply: 2.0  # voltage divider ratio
```

---

### Module 2: Rain

**Sensors:**

| Sensor | Function | Interface | Notes |
|--------|----------|-----------|-------|
| Hall effect (SS49E or similar) | Tipping bucket tip detection | GPIO interrupt / ULP wake | Each tip = known volume of rainfall |

**Mechanical:**

- Tipping bucket mechanism with calibrated volume per tip
- Collection funnel with known area (determines mm-per-tip calculation)
- Self-levelling base or spirit level indicator
- Debris screen over funnel opening
- Design to WMO collection area guidelines where practical

**Compute:**

- ESP32-S3
- ULP wakes on tip interrupt, increments counter
- Main CPU wakes on schedule OR after N tips, transmits count + battery via ESP-NOW
- Can use much longer sleep intervals than wind module (rain changes slowly)

**Power:**

- Same solar + LiPo architecture as wind module
- Longer battery life expected due to less frequent wake

**Calibration:**

- Measure actual water volume per tip using syringe/graduated cylinder
- Adjust tip screws for equal volume on both sides of bucket
- Calculate: mm per tip = (volume per tip in mL) / (funnel collection area in cm²) × 10

**3D Printed Parts:**

- Funnel with debris screen
- Tipping bucket assembly (dual bucket + pivot + magnet pocket)
- Base housing with levelling feet or mounting flange
- ESP32 + battery enclosure (sealed, below bucket)

---

### Module 3: Environment

**Sensors:**

| Sensor | Function | Interface | Notes |
|--------|----------|-----------|-------|
| BME280 | Temperature, humidity, barometric pressure | I2C | ±0.5°C, ±3% RH, ±1 hPa |

**Mechanical:**

- Multi-ring Stevenson-style radiation shield
- Designed for passive airflow (no fan for v1 — add FARS in future version)
- Shield ring geometry: study Davis VP2 radiation shield for spacing/angle
- Mount at 1.2-1.5m height per WMO guidelines
- BME280 positioned in centre of shield, away from housing walls

**Compute:**

- ESP32-S3
- Simple deep sleep cycle: wake, read BME280, transmit, sleep
- Update interval: 60 seconds is sufficient for environmental data

**Power:**

- Same solar + LiPo architecture
- Longest battery life of all modules — minimal wake time, no pulse counting

**3D Printed Parts:**

- Radiation shield rings (multiple identical parts, snap-fit assembly)
- Central sensor mount
- Top cap (rain deflection)
- Base plate with mast clamp
- Consider: print rings in white ASA for maximum solar reflectivity

---

### Module 4: Gateway

**Function:** Receive ESP-NOW from all outdoor modules, expose to Home Assistant via ESPHome native API.

**Hardware:**

- ESP32-S3 (or standard ESP32 — power isn't a concern here)
- USB/mains powered (lives indoors)
- Optional: e-ink or small TFT display for at-a-glance readings
- Optional: buzzer for alerts (frost, high wind)

**Software:**

- ESPHome configuration
- ESP-NOW receiver (registers MAC addresses of outdoor modules)
- Exposes all received sensor values as HA entities
- Handles unit conversion, derived values (wind chill, dew point, heat index)
- Timestamps last-received for each module (detect offline modules)

**Derived values to calculate on gateway:**

- Wind chill (from wind speed + temperature)
- Dew point (from temperature + humidity)
- Heat index (from temperature + humidity)
- Rainfall rate (mm/hr from tip frequency)
- Wind gust (max speed over reporting interval — requires ULP peak tracking on wind module)
- Pressure trend (rising/falling/steady over last 3 hours)
- Beaufort scale (from wind speed)

---

## Communication Protocol

All outdoor modules transmit a standardised ESP-NOW packet to the gateway.

```c
typedef struct {
    uint8_t   module_type;      // 0x01=wind, 0x02=rain, 0x03=env
    uint8_t   firmware_version;
    uint16_t  battery_mv;       // battery voltage in millivolts
    uint16_t  solar_mv;         // solar panel voltage in millivolts
    uint32_t  sequence;         // incrementing packet counter
    uint32_t  uptime_sec;       // seconds since last reset
    
    union {
        struct {
            float   wind_speed_ms;    // m/s
            float   wind_dir_deg;     // 0-359.9 degrees
            float   wind_gust_ms;     // max speed since last report
            uint32_t pulse_count;     // raw pulse count (for calibration)
        } wind;
        
        struct {
            uint32_t tip_count;       // total tips since reset
            uint32_t tips_since_last; // tips since last transmission
        } rain;
        
        struct {
            float   temperature_c;
            float   humidity_pct;
            float   pressure_hpa;
        } env;
    } data;
} __attribute__((packed)) oya_packet_t;
```

**Transmission strategy:**

- Wind module: every 10 seconds (wind is fast-changing)
- Rain module: every 60 seconds, OR immediately on tip event
- Env module: every 60 seconds
- All modules: include battery/solar voltage in every packet
- Gateway: tracks last-seen timestamp per module, marks stale after 3× expected interval

---

## Bill of Materials (per module, approximate)

### Wind Module
| Component | Approx Cost (NZD) | Source |
|-----------|-------------------|--------|
| ESP32-S3 DevKit | $15-20 | AliExpress/DigiKey |
| AS5600 magnetic encoder | $3-5 | AliExpress |
| Hall effect sensor (SS49E) | $1-2 | AliExpress |
| 6V 2W solar panel | $8-12 | AliExpress |
| TP4056 charge board | $1-2 | AliExpress |
| 18650 LiPo cell | $5-10 | Local/AliExpress |
| 608ZZ bearings (x2) | $2-3 | Local hardware |
| Diametric magnet (6x3mm) | $1-2 | AliExpress |
| Misc (wire, connectors, resistors) | $5 | — |
| 3D print filament (ASA) | $5-10 | — |
| **Total** | **~$50-70** | |

### Rain Module
| Component | Approx Cost (NZD) | Source |
|-----------|-------------------|--------|
| ESP32-S3 DevKit | $15-20 | AliExpress/DigiKey |
| Hall effect sensor (SS49E) | $1-2 | AliExpress |
| 6V 2W solar panel | $8-12 | AliExpress |
| TP4056 charge board | $1-2 | AliExpress |
| 18650 LiPo cell | $5-10 | Local/AliExpress |
| Small magnet | $1 | AliExpress |
| Misc (wire, connectors) | $5 | — |
| 3D print filament (ASA) | $5-10 | — |
| **Total** | **~$45-60** | |

### Env Module
| Component | Approx Cost (NZD) | Source |
|-----------|-------------------|--------|
| ESP32-S3 DevKit | $15-20 | AliExpress/DigiKey |
| BME280 breakout | $3-5 | AliExpress |
| 6V 2W solar panel | $8-12 | AliExpress |
| TP4056 charge board | $1-2 | AliExpress |
| 18650 LiPo cell | $5-10 | Local/AliExpress |
| Misc (wire, connectors) | $3 | — |
| 3D print filament (ASA, white) | $5-10 | — |
| **Total** | **~$40-60** | |

### Gateway
| Component | Approx Cost (NZD) | Source |
|-----------|-------------------|--------|
| ESP32-S3 DevKit | $15-20 | AliExpress/DigiKey |
| USB-C cable + power supply | $5-10 | — |
| Optional: e-ink display | $15-25 | AliExpress |
| Enclosure (3D printed or off-shelf) | $5 | — |
| **Total** | **~$25-55** | |

**Full station total: ~$160-245 NZD** (vs $200-500+ for equivalent commercial)

---

## Development Phases

### Phase 1: Wind Module Prototype
- [ ] Source ESP32-S3, hall effect sensor, AS5600, bearings, magnets
- [ ] Design and print anemometer cups (PLA for iteration)
- [ ] Design and print wind vane
- [ ] Bench test: hall effect pulse counting on ESP32
- [ ] Bench test: AS5600 direction reading over I2C
- [ ] Basic ESPHome config with direct Wi-Fi (skip ESP-NOW for v0.1)
- [ ] Verify readings appear in Home Assistant
- [ ] Car roof calibration run
- [ ] Design mast mount and weatherproof enclosure
- [ ] Print in ASA, deploy outdoors

### Phase 2: Gateway + ESP-NOW
- [ ] Implement ESP-NOW transmitter on wind module
- [ ] Build gateway with ESP-NOW receiver
- [ ] ESPHome config exposing received values as HA sensors
- [ ] Test range and reliability
- [ ] Add packet loss monitoring / stale detection

### Phase 3: Rain Module
- [ ] Design tipping bucket mechanism
- [ ] Calibrate tip volume
- [ ] ULP wake-on-tip implementation
- [ ] Integrate with gateway

### Phase 4: Environment Module
- [ ] Design radiation shield (study Davis VP2 geometry)
- [ ] BME280 integration (simplest sensor work)
- [ ] Validate temperature accuracy vs reference thermometer
- [ ] Integrate with gateway

### Phase 5: Polish
- [ ] Derived values on gateway (wind chill, dew point, etc.)
- [ ] Battery life validation (target: 1 month+ without sun)
- [ ] Documentation, calibration guides, assembly instructions
- [ ] GitHub release with STLs, ESPHome configs, BOM

### Future / Stretch
- [ ] Fan-aspirated radiation shield (FARS) for env module
- [ ] UV/solar radiation sensor (add-on for env module)
- [ ] Lightning detection module (AS3935)
- [ ] Soil moisture module (capacitive, for garden use)
- [ ] Matter bridge (when Matter spec supports weather clusters)
- [ ] Custom PCB design (v2 — reduce module size/cost)
- [ ] LoRa variant for farm-scale deployment
- [ ] Weather Underground / Ecowitt.net upload from gateway

---

## Repository Structure

```
oya/
├── README.md
├── SPEC.md                    # This document
├── LICENSE                    # MIT or similar
├── hardware/
│   ├── wind/
│   │   ├── stl/               # Print-ready STL files
│   │   ├── source/            # CAD source (Fusion 360 / FreeCAD)
│   │   └── BOM.md
│   ├── rain/
│   │   ├── stl/
│   │   ├── source/
│   │   └── BOM.md
│   ├── env/
│   │   ├── stl/
│   │   ├── source/
│   │   └── BOM.md
│   └── gateway/
│       └── BOM.md
├── firmware/
│   ├── common/
│   │   ├── espnow_protocol.h  # Shared packet definitions
│   │   └── config.h           # Pin definitions, calibration constants
│   ├── wind/
│   │   └── oya-wind.yaml   # ESPHome config
│   ├── rain/
│   │   └── oya-rain.yaml   # ESPHome config
│   ├── env/
│   │   └── oya-env.yaml    # ESPHome config
│   └── gateway/
│       └── oya-gateway.yaml
├── calibration/
│   ├── wind-speed.md          # Car roof procedure
│   ├── wind-direction.md      # Compass alignment procedure
│   ├── rain-gauge.md          # Volumetric calibration
│   └── temperature.md         # Ice water reference
└── docs/
    ├── assembly/
    │   ├── wind.md
    │   ├── rain.md
    │   ├── env.md
    │   └── gateway.md
    ├── architecture.md
    └── images/
```

---

## Open Questions

1. **ESP-NOW + ESPHome integration** — ESPHome doesn't natively support ESP-NOW as a transport. Options: (a) custom component, (b) external_components from community repos, (c) use ESPHome on gateway only and raw Arduino/ESP-IDF on sensor modules. Need to evaluate maturity of community ESP-NOW components.

2. **ULP programming** — ESP-IDF supports ULP programming but ESPHome doesn't expose it directly. Sensor modules may need hybrid firmware (ESPHome + custom ULP binary) or pure ESP-IDF. This affects developer experience and OTA update story.

3. **AS5600 mounting precision** — the magnet must be centred over the IC within ~1mm for accurate readings. Needs a well-designed print tolerance or adjustment mechanism.

4. **Anemometer cup design** — hemispherical vs conical cups have different drag coefficients and linearity. Need to research which geometry gives the most linear speed-to-RPM relationship for the 0-60 km/h range relevant to Hamilton.

5. **Solar panel sizing** — 2W may be overkill or insufficient depending on actual deep sleep current and Hamilton's winter solar hours (~3-4h useful). Need to measure actual current draw before finalising.

6. **Bearing selection for outdoor use** — 608ZZ are cheap but not sealed against water ingress. 608-2RS (rubber sealed) are better for outdoor. Alternatively, consider PTFE bushings which are self-lubricating and don't corrode.

7. **Regulatory** — NZ R-NZ compliance for any RF-transmitting device sold commercially. Not relevant for personal use / open-source plans, but worth noting for the "startup joke becoming real" scenario.

---

## References & Inspiration

- [oliverruoff/weatherstation](https://github.com/oliverruoff/weatherstation) — ESP32 + BME280 + ADS1115, 3D printed, MakerWorld STLs
- [hugokernel/esphome-weather-station](https://github.com/hugokernel/esphome-weather-station) — ESPHome config reference, Elektor hardware
- [Fattelodasolo/Weather-Station-ESP32---ESPHome](https://github.com/Fattelodasolo/Weather-Station-ESP32---ESPHome) — Solar + deep sleep + ESPHome
- [SS4H-RG Smart Rain Gauge](https://smartsolutions4home.com/ss4h-rg-rain-gauge/) — ESP32 deep-sleep rain gauge with hall sensor
- [cerevisis/ESP32-Weather-Station](https://github.com/cerevisis/ESP32-Weather-Station) — Full-featured with web UI, custom PCB, helical radiation screen
- Davis Vantage Pro2 — radiation shield geometry reference
- WMO Guide to Meteorological Instruments and Methods of Observation (WMO-No. 8) — siting and measurement standards
