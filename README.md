# zmk-dax-modules

ZMK modules shared by the dax-series keyboards. Each feature is off unless its
Kconfig option is set, so a keyboard takes only what it needs.

Built against the ZMK main line (Zephyr 4.1), `cormoran/zmk`
`main+custom-studio-protocol`.

| Feature | Kconfig | Needs | What it does |
|---|---|---|---|
| OS layer | `CONFIG_ZMK_OS_LAYER`, `CONFIG_ZMK_OS_LAYER_PROFILE_<n>=<layer>` | BLE | Keeps a layer active, locked, while a given BLE profile is selected. A non-locking `&to` does not drop it. |
| Gestures | `CONFIG_ZMK_DAX_GESTURE` (on when the devicetree has a `dax,input-processor-gesture` node), `CONFIG_ZMK_DAX_GESTURE_MAX_GESTURES` | `CONFIG_ZMK_POINTING` | Stroke gestures on a pointing device. Gesture sets are chosen by the active layer; see `dts/bindings/input_processors/dax,input-processor-gesture.yaml`. |
| Runtime gestures | `CONFIG_ZMK_DAX_GESTURE_RUNTIME` (on by default with `CONFIG_ZMK_BEHAVIOR_LOCAL_IDS`) | `CONFIG_ZMK_BEHAVIOR_LOCAL_IDS` | Keeps the gesture tuning, profiles and gestures as typed dax settings of the `dax_gesture` owner, with the devicetree as defaults: an unset slot reads as its devicetree value, so nothing is written for it. Like every dax setting, an edit or a reset stays in RAM until a save. Keys and forms: `proto/dax/settings/settings.proto`. |
| Gesture events | `CONFIG_ZMK_DAX_GESTURE_RPC` (on by default with Studio RPC) | `cormoran/zmk` custom Studio RPC | Reports recognized strokes and fired gestures to a client that asks, and captures a drawn pattern for it. Wire format is at the top of `src/gesture/gesture_rpc.c`. |
| Pointer modes | `CONFIG_ZMK_DAX_POINTER` (on when the devicetree has a `dax,input-processor-pointer` node), `CONFIG_ZMK_DAX_POINTER_MODE` (on when it has a `dax,behavior-pointer-mode` node) | `CONFIG_ZMK_POINTING` | An input processor that rotates, swaps, inverts or turns into scrolling relative movement; see `dts/bindings/input_processors/dax,input-processor-pointer.yaml`. Each processor is a pointer mode: it applies while its own condition holds (always, on chosen layers, or never) and while a key calls it, `&dax_mode_hold <slot>` while pressed or `&dax_mode_toggle <slot>` from one press to the next (include `<behaviors/pointer_mode.dtsi>`; a toggle is not stored). Every mode that is on applies its direction settings, in chain order. A processor without a `display-name` is a free slot, a mode a settings app creates by naming it. Its values are typed dax settings of the `dax_pointer` owner, one slot per processor in devicetree order, with the devicetree as defaults; an edit or a reset stays in RAM until a save. The owner also holds the mouse layer, a layer held while the device moves, which stays while a mode is called; a layer to hold is a layer id, as every layer mask names layer ids, so a layer keeps its settings when layers are reordered. Adapted from `cormoran/zmk-module-runtime-input-processor`, without its inertia and axis snap. |
| Pointer speed | `CONFIG_ZMK_DAX_POINTER_SPEED` (on when the devicetree has a `dax,input-processor-speed` node) | Pointer modes; for the sensor, `zmk-driver-paw3222` | The last step of the listener's chain: the speed of the pointer and of scrolling is a curve from how fast the ball rolls (measured over 60 ms) to CPI or scroll steps per inch, up to six points, flat outside them and smooth between. The base curves (`base_pointer_curve`, `base_scroll_curve`, defaults from the node) apply until a mode that is on has a `pointer_curve` or `scroll_curve` of its own; a mode a key called wins over one on by its condition, and the one that came on last wins among either. It sets the PAW3222 its `sensor` names to the lowest resolution at or above the highest point of every pointer curve, so a curve only scales counts down, and a gesture node with `stroke-cpi` keeps its strokes that long on the ball. The `dax_pointer` Studio subsystem reports the measured speed to a client that asks; wire format at the top of `src/pointer/pointer_rpc.c`. Curves, their forms and the rule: `proto/dax/settings/settings.proto` and `dts/bindings/input_processors/dax,input-processor-speed.yaml`. |
| Encoder bindings | `CONFIG_ZMK_DAX_ENCODER` (on when the devicetree has a `dax,behavior-encoder` node; central only) | ZMK behavior local ids, a `zmk,keymap-sensors` node | A sensor behavior for a layer's `sensor-bindings` that plays its `cw-binding` / `ccw-binding` for each step, held `tap-ms`; see `dts/bindings/behaviors/dax,behavior-encoder.yaml`. The binding of each sensor, layer and direction is a typed dax setting of the `dax_encoder` owner, with the devicetree as default; an edit or a reset stays in RAM until a save. A slot is counted by layer id, as ZMK plays sensors, layer first: `(layer id × sensors + sensor) × 2 + direction`, so added layers move no slot. Builds before that counted the sensor first; with two sensors, reset every saved binding and save before moving across. Name the nodes `dax_enc_*`. |
| Reboot | `CONFIG_ZMK_DAX_SYSTEM_RPC` (off by default) | `cormoran/zmk` custom Studio RPC | The `dax_system` subsystem restarts the keyboard, normally or into its UF2 bootloader, when a client asks, so a new firmware can be copied on without a key press. Anyone the Studio RPC answers, over USB or a paired BLE host, can do this, so a keyboard turns it on in its own configuration. Wire format: `proto/dax/system/system.proto`. |
| Hold macro | `CONFIG_ZMK_DAX_HOLD_MACRO` (on when the devicetree has a `dax,behavior-hold-macro` node and `CONFIG_ZMK_DAX_MACRO` is on) | `CONFIG_ZMK_DAX_MACRO` | `&dax_hold_macro <press slot> <release slot>` plays one dax macro on press and another on release, so a macro can hold a modifier or a layer while the key is down. Include `<behaviors/hold_macro.dtsi>`. Both plays go to the macro play queue, so they come out in order. |
| Settings | `CONFIG_ZMK_DAX_SETTINGS` (selected by the features that use it), `CONFIG_ZMK_DAX_SETTINGS_VALUE_MAX_SIZE` | Zephyr settings | Values a feature edits at runtime (`include/dax/settings.h`): bytes per slot in RAM, written to the Zephyr setting `dax/<owner>/<key>[/<slot>]` by a save, only where they differ from what was last saved, and put back by a discard. A value is not decoded while settings load; a feature decodes it when it reads it. A typed setting also declares its kind (INT32 with a range, BOOL or BYTES), its default and whether it is read only, and `CONFIG_ZMK_DAX_SETTINGS_STUDIO_RPC` (on by default with Studio) lists, checks and writes those over the `dax_settings` subsystem by owner and key (`proto/dax/settings/settings.proto`). |
| Combos | `CONFIG_ZMK_DAX_COMBO` (off by default; central only), `CONFIG_ZMK_DAX_COMBO_STUDIO_RPC` (on by default with Studio), `CONFIG_ZMK_DAX_COMBO_MAX_COMBOS` | ZMK built with its `src/combo.c` (it is, on a central) | Combos edited at runtime under the `dax_combo` subsystem, with a `dax,runtime-combo-defaults` node as defaults. Each slot is one record in the dax settings layer (layout at the top of `src/combo/combo_settings.c`), and every edit, a reset included, stays in RAM until a save. They are matched by a copy of ZMK's `src/combo.c` (`src/combo/combo_engine.c`), placed in the event chain where ZMK's own combos sit, so a combo pressed while a hold-tap is undecided behaves as a `zmk,combos` combo does. The RPC is that of `cormoran/zmk-feature-runtime-combo`, with a one-key combo allowed and no `persist` flag. Do not add a `zmk,combos` node to the same build: both number their virtual key positions from the same start. When updating ZMK, diff `combo_engine.c` against the new `src/combo.c`; the build stops if `src/combo.c` is renamed. |
| Macros | `CONFIG_ZMK_DAX_MACRO` (off by default; central only), `CONFIG_ZMK_DAX_MACRO_STUDIO_RPC` (on by default with Studio), `CONFIG_ZMK_DAX_MACRO_COUNT`, `CONFIG_ZMK_DAX_MACRO_PLAY_QUEUE` | ZMK behavior local ids | `&dax_macro <slot>` (include `<behaviors/dax_macro.dtsi>`) plays the macro in a fixed slot, edited at runtime under the `dax_macro` subsystem (`proto/dax/macro/macro.proto`), with a `dax,runtime-macro-defaults` node as defaults. Each slot is one record in the dax settings layer (layout at the top of `src/macro/macro_settings.c`, steps as in `cormoran/zmk-feature-runtime-macro`), and every edit, creating, renaming, deleting and resetting a macro included, stays in RAM until a save. An unset slot shows its default, so nothing is written at boot; a default cannot be deleted, and a reset puts it back. Two macros never share a name: a create, a rename or a reset that would give a slot the name another slot shows is refused. A play while another macro plays waits in a queue; a macro plays one step at a time from its own work item, not through ZMK's behavior queue, so a long one is never cut short. |
| Split idle interval | `CONFIG_ZMK_DAX_SPLIT_IDLE_CONN` (off by default; split central only), `CONFIG_ZMK_DAX_SPLIT_IDLE_CONN_INTERVAL` (1.25 ms units, default 24 = 30 ms) | BLE split | A central attends every connection event of its link to a peripheral, so the link costs the central its radio at `CONFIG_ZMK_SPLIT_BLE_PREF_INT` even when nothing is typed. While ZMK is idle (`CONFIG_ZMK_IDLE_TIMEOUT`), the central sets the idle interval on that link, and `CONFIG_ZMK_SPLIT_BLE_PREF_INT` again on activity; a peripheral that connects while idle gets the idle interval a few seconds later. Until the change back takes effect, keys from the peripheral arrive up to one idle interval late, so a fast roll from a peripheral key to a central key can reach the host in the wrong order. The build stops if `CONFIG_ZMK_SPLIT_BLE_PREF_TIMEOUT` is too short for the idle interval. |
| Split peripheral sleep | `CONFIG_ZMK_DAX_SPLIT_PERIPHERAL_SLEEP` (off by default; split peripheral only, with `CONFIG_ZMK_SLEEP` off), `CONFIG_ZMK_DAX_SPLIT_PERIPHERAL_SLEEP_TIMEOUT` (ms, default 300000) | BLE split | Replaces `CONFIG_ZMK_SLEEP` on a peripheral. ZMK's sleep counts only the peripheral's own input, so it puts the peripheral to sleep while the central is in use, and the central then scans for it until it is back. With this, the peripheral stays awake while connected to the central and enters deep sleep once the central has been gone for the timeout, unless on USB power. Its keys wake it, as with `CONFIG_ZMK_SLEEP`. |

## Tests

Logic that does not need Zephyr is kept apart from the ZMK glue and tested on the host:

```sh
tests/gesture_core/run.sh
tests/curve/run.sh
```

The directories under `tests/gesture/`, `tests/hold-macro/`, `tests/macro/`, `tests/pointer/`,
`tests/encoder/`, `tests/combo/` and `tests/combo-zmk/` are ZMK `native_sim` tests: a keymap,
mocked key, pointer and encoder input, and the HID reports expected from them. They run from a
west workspace that has this module checked out, the same way ZMK's own tests do (`west build -b
native_sim//zmk_test_mock` with `-DZMK_CONFIG=<test dir>`). `zmk-config-dax6` has a runner for
them (`tests/run.sh`).

`tests/combo-zmk/` is ZMK's own `app/tests/combo/` with the compatible changed to
`dax,runtime-combo-defaults` and the snapshots kept, so it fails if the combo engine stops matching
ZMK. The only other change is in `layer-filter-0`, `layer-filter-1` and `overlapping-combos-0`,
whose one-hour timeout becomes 65535ms, the most the storage holds.

## Use

```yaml
# config/west.yml
- name: zmk-dax-modules
  remote: wadackel
  revision: <commit SHA>
```

The features here are edited with [daxial](https://github.com/wadackel/daxial):
the typed settings (pointer modes and speed curves, encoder bindings and gestures)
through the `dax_settings` Studio RPC (`proto/dax/settings/settings.proto`), the
combos through `dax_combo`, the macros through `dax_macro`.
