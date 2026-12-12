# RP2040 WS2812 Controller

**[Русский](#русский) · [English](#english) · [Список эффектов / Effect list](#список-эффектов--effect-list)**

![Схема подключения / Wiring diagram](docs/wiring.svg)

---

## Русский

### О проекте

Контроллер адресной светодиодной ленты WS2812 (до 500 светодиодов) на плате **Waveshare RP2040-Zero** с управлением от **пульта 433 МГц**, кнопки BOOT на плате и через **Serial Monitor**.

Возможности:

- **149 общих эффектов**: радуги, огонь, океан, кометы, салют, северное сияние и т.д. (полный список в [конце файла](#список-эффектов--effect-list));
- **одноцветный режим**: 16 основных цветов × 10 оттенков и 20 эффектов в выбранном цвете плюс ровное свечение;
- плавная анимация: расчёт во float, дробные позиции (свет «перетекает» между соседними диодами), ~200 кадров/с, гамма-коррекция и временной дизеринг, поэтому на низкой яркости нет ступенек;
- плавный переход между эффектами (1,5 с) и плавное включение/выключение (0,5 с);
- автосмена эффектов (по умолчанию каждые 30 с);
- длина ленты задаётся прямо на месте, без перепрошивки: кнопкой BOOT или пультом;
- настройки сохраняются во flash и восстанавливаются после включения питания;
- встроенный светодиод платы (GP16) показывает текущий эффект или выбранный цвет.

Приём пульта работает на втором ядре RP2040. `strip.show()` на ~2 мс блокирует прерывания первого ядра в каждом кадре, и на одном ядре rc-switch терял бы фронты сигнала.

### Компоненты

| Компонент | Примечание |
|---|---|
| Waveshare RP2040-Zero | можно другую плату на RP2040, если поправить номера пинов |
| Лента WS2812 / WS2812B, 5 В | от 8 до 500 светодиодов |
| Приёмник 433 МГц RX470C-V01 | супергетеродинный; другие приёмники с выходом DATA тоже подойдут |
| Пульт 433 МГц | 24-битные коды, протокол 1 (EV1527 и аналоги) |
| Блок питания 5 В | по току ленты, см. [Питание](#питание) |
| Резистор 330 Ом | в линию данных ленты |
| Конденсатор 1000 мкФ × 10 В | рекомендуется, параллельно питанию ленты |
| Провод ~17,3 см | антенна приёмника (¼ волны для 433 МГц) |

### Подключение

| Откуда | Куда |
|---|---|
| DIN ленты | **GP0** через резистор 330 Ом |
| +5V ленты | +5 В внешнего блока питания (**не от USB платы!**) |
| GND ленты | GND блока питания **и** GND платы (земля общая) |
| RX470C VCC | **3V3** платы (**не 5V!**) |
| RX470C GND | GND |
| RX470C DATA | **GP2** (любой из двух пинов DATA, они соединены на плате приёмника) |
| RX470C ANT | провод ~17,3 см |

Пояснения:

- **Приёмник питается от 3,3 В**, чтобы уровень сигнала DATA не превышал допустимые для RP2040 3,3 В. При питании от 5 В приёмник выдаст на GP2 5 В.
- **Резистор 330 Ом** ставьте ближе к ленте. Он гасит отражения в линии данных и защищает первый светодиод.
- **Общая земля обязательна**: без неё лента будет мигать случайными цветами или не будет работать вовсе.
- Логический уровень GP0 3,3 В. Большинство лент WS2812B работают с ним напрямую. Если первый светодиод ведёт себя нестабильно, поставьте преобразователь уровня (например, 74AHCT125) или укоротите провод от платы до ленты.
- Плата питается от USB. Её можно питать и от того же блока питания через пин 5V, но тогда не подключайте одновременно USB, если не уверены, что на плате есть защитный диод.

### Питание

Один светодиод WS2812 на полной белой яркости потребляет около 60 мА:

| Светодиодов | Максимальный ток (белый, 255) |
|---|---|
| 64 | ~3,8 А |
| 150 | ~9 А |
| 300 | ~18 А |
| 500 | ~30 А |

На практике ток заметно ниже: стартовая яркость 10 из 255, а эффекты редко зажигают всю ленту белым. Блок питания всё равно выбирайте с запасом. Для длинных лент (от ~150 светодиодов) подводите +5 В и GND к ленте в нескольких местах, иначе к концу ленты цвета уйдут в жёлтый/красный из-за падения напряжения.

### Прошивка

1. Установите [Arduino IDE](https://www.arduino.cc/en/software).
2. Добавьте ядро Earle Philhower: *Файл → Настройки → Дополнительные ссылки для менеджера плат*:
   ```
   https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json
   ```
   Затем *Инструменты → Плата → Менеджер плат* → установите **Raspberry Pi Pico/RP2040/RP2350**.
3. Установите библиотеки через *Менеджер библиотек*:
   - **Adafruit NeoPixel**;
   - **rc-switch** (автор sui77).

   `EEPROM` входит в состав ядра.
4. Выберите плату **Waveshare RP2040 Zero**.
5. Откройте `rp2040-ws2812-controller.ino` и загрузите. Если плата не определяется, зажмите BOOT, подключите USB и отпустите кнопку: плата появится как диск, и загрузка пройдёт.

### Настройки в скетче

Константы в начале `rp2040-ws2812-controller.ino`:

| Константа | По умолчанию | Назначение |
|---|---|---|
| `STRIP_PIN` | `0` | пин данных ленты |
| `STRIP_COUNT` | `64` | длина ленты, пока она не задана в режиме настройки |
| `MAX_LEDS` | `500` | максимальная длина (под неё выделяется память) |
| `BRIGHTNESS` | `10` | яркость при первом запуске, 0..255 |
| `DITHER` | `0` | временной дизеринг: 1 — вкл., 0 — выкл. |
| `MIN_LEVEL` | `0.35` | пиксели тусклее этой доли ступени гасятся (чистые концы хвостов) |
| `FRAME_US` | `5000` | длительность кадра в мкс (5000 = 200 кадров/с) |
| `XFADE_MS` | `1500` | длительность перехода между эффектами |
| `AUTO_MS` | `30000` | период автосмены при первом запуске |
| `FADE_MS` | `500` | плавное включение/выключение |
| `LONG_MS` | `1000` | удержание BOOT для переключения автосмены |
| `SETUP_MS` | `5000` | удержание BOOT для входа в режим настройки и выхода из него |
| `DOUBLE_MS` | `400` | окно двойного нажатия |
| `SETUP_LEVEL` | `40` | яркость в режиме настройки длины |
| `RF_PIN` | `2` | пин данных приёмника |
| `RF_GAP_MS` | `200` | пауза между пакетами, после которой нажатие считается новым |
| `RF_REPEAT_MS` | `150` | шаг автоповтора Bright± / Speed± при удержании |
| `RF_*` | `0xD1001`… | коды кнопок пульта |

Если цвета перепутаны (например, вместо красного горит зелёный), замените `NEO_GRB` на `NEO_RGB` в объявлении `strip`.

#### Свой пульт

Коды в скетче сняты с конкретного пульта. Чтобы подключить другой, откройте Serial Monitor (115200) и нажимайте кнопки: на каждый незнакомый код скетч выведет строку вида

```
Remote: unknown code 0xA1B2C3
```

Подставьте эти коды в `RF_ONOFF`, `RF_LIGHT`, `RF_MODE_UP` и остальные `#define`. Скетч принимает только 24-битные коды.

### Управление

#### Пульт 433 МГц

| Кнопка | Действие |
|---|---|
| **ON/OFF** | плавно погасить / включить ленту. При выключении настройки сохраняются во flash |
| **Light** | вкл/выкл автосмену эффектов; в одноцветном режиме — вернуться к общим эффектам |
| **Mode+** | следующий эффект (в одноцветном режиме — следующий одноцветный) |
| **Mode−** | предыдущий эффект (в одноцветном режиме — предыдущий одноцветный) |
| **Bright+** / **Bright−** | яркость ×1,2 / ÷1,2 за шаг; удержание — плавно |
| **Speed+** / **Speed−** | скорость ×1,15 / ÷1,15 за шаг (0,05…10); удержание — плавно |
| **100%** | войти в одноцветный режим; следующие нажатия — следующий из 16 основных цветов |
| **50%** | войти в одноцветный режим; следующие нажатия — следующий из 10 оттенков цвета |
| **25%** | ровное свечение выбранным оттенком |

Любая кнопка, кроме ON/OFF, включает погашенную ленту.

#### Кнопка BOOT на плате

| Действие | Результат |
|---|---|
| короткое нажатие | следующий эффект |
| удержание 1…5 с и отпустить | вкл/выкл автосмену эффектов |
| удержание 5 с | режим настройки длины ленты (кнопку можно отпустить, когда лента мигнёт синим) |

#### Одноцветный режим

Вся лента светится выбранным цветом или показывает одноцветный эффект.

- **Основные цвета (16)**: красный, оранжевый, янтарный, жёлтый, лайм, зелёный, мятный, бирюзовый, голубой, небесный, синий, фиолетовый, пурпурный, малиновый, розовый, белый.
- **Оттенки (10)**: от насыщенного к пастельному; у белого — цветовая температура от тёплой к холодной. При смене основного цвета оттенок сбрасывается на первый.
- **Эффекты (20)**, листаются Mode± по кругу: дыхание, моргание, волна, комета, встречные кометы, сканер, сияние, мерцание звёзд, искры, заполнение, бегущие огни, пульс из центра, свеча, метеоритный дождь, сердцебиение, переливы, лава, капли, полосы, вспышки. Ровный свет в этот круг не входит, он включается кнопкой **25%**.

Смена цвета и оттенка плавная, эффект при этом продолжает работать. Автосмена в одноцветном режиме не действует. Кнопка **Light** возвращает к последнему общему эффекту.

#### Режим настройки длины ленты

1. Зажмите **BOOT** на 5 секунд. Лента трижды мигнёт синим, встроенный светодиод станет белым.
2. Горят первые K светодиодов: последний зелёный, каждый 10-й жёлтый (удобно считать), остальные тускло-белые.
3. Настройте длину так, чтобы зелёный светодиод оказался последним на ленте:
   - нажатие BOOT — +1 светодиод;
   - двойное нажатие BOOT — −1 светодиод;
   - **Speed+** / **Speed−** на пульте — +1 / −1, удержание — быстро.
4. Зажмите **BOOT** на 5 секунд. Лента дважды мигнёт зелёным, длина сохранится во flash.

Минимальная длина 8 светодиодов (на меньшую эффекты не рассчитаны), максимальная `MAX_LEDS` (500).

#### Serial Monitor

Скорость 115200, окончание строки «New Line» (при «No line ending» команда выполнится через 100 мс после последнего символа).

| Команда | Действие |
|---|---|
| `12` | эффект № 12 (1…149) |
| `fire` | первый эффект, в названии которого есть этот текст. Названия английские, строчными буквами, как в [списке](#список-эффектов--effect-list) |
| `n` / `p` | следующий / предыдущий эффект |
| `s 1.5` | скорость (0,05…10, 1 — обычная) |
| `b 40` | яркость (0…255) |
| `a` | вкл/выкл автосмену |
| `a 20` | автосмена каждые 20 с (1…3600) и включить её |
| `l` | список эффектов (`>` отмечает текущий) |
| `i` | текущие настройки |
| `h` или `?` | справка |

Скетч также пишет в Serial текущий эффект, яркость, скорость, цвет и коды неизвестных кнопок пульта.

### Встроенный светодиод

| Режим | Цвет встроенного светодиода (GP16) |
|---|---|
| общие эффекты | оттенок зависит от номера эффекта (по кругу цветов от 1-го до 149-го) |
| одноцветный режим | выбранный цвет |
| настройка длины | белый |

При каждой принятой команде пульта встроенный светодиод гаснет на 100 мс (`BLINK_MS`) и возвращается к прежнему цвету.

### Сохранение настроек

Во flash сохраняются эффект, яркость, скорость, автосмена и её период, длина ленты, одноцветный режим (цвет, оттенок, эффект).

Запись происходит **только** в двух случаях:

- лента погасла по кнопке **ON/OFF** пульта;
- выход из режима настройки длины.

Если отключить питание, не выключив ленту кнопкой ON/OFF, последние изменения не сохранятся. Flash перезаписывается, только если настройки действительно изменились.

### Возможные проблемы

| Проблема | Что проверить |
|---|---|
| лента не горит или мигает случайными цветами | общая земля платы и ленты; DIN, а не DOUT; резистор в линии данных |
| цвета перепутаны | `NEO_GRB` → `NEO_RGB` |
| к концу ленты цвета желтеют | падение напряжения: подведите питание в нескольких точках |
| пульт не реагирует | питание приёмника 3V3, провод DATA на GP2, антенна; в Serial должны появляться строки «Remote: unknown code» — если появляются, замените коды `RF_*` |
| горит только часть ленты | задайте длину в режиме настройки |
| настройки не сохраняются | выключайте ленту кнопкой ON/OFF перед отключением питания |

---

## English

### About

A controller for WS2812 addressable LED strips (up to 500 LEDs) built on the **Waveshare RP2040-Zero**. It is controlled by a **433 MHz remote**, the on-board BOOT button, and the **Serial Monitor**.

Features:

- **149 general effects**: rainbows, fire, ocean, comets, fireworks, aurora and more (full list [at the end](#список-эффектов--effect-list));
- **single-color mode**: 16 base colors × 10 shades, 20 effects in the selected color plus steady light;
- smooth animation: float math, fractional positions (light flows between neighboring LEDs), ~200 fps, gamma correction and temporal dithering, so there is no stepping at low brightness;
- 1.5 s crossfade between effects and 0.5 s fade on power on/off;
- automatic effect cycling (every 30 s by default);
- strip length is set on site without reflashing, with the BOOT button or the remote;
- settings are stored in flash and restored at power-up;
- the on-board LED (GP16) shows the current effect or selected color.

Remote reception runs on the second RP2040 core. `strip.show()` blocks interrupts on the first core for ~2 ms each frame, and rc-switch on a single core would lose signal edges.

### Parts

| Part | Note |
|---|---|
| Waveshare RP2040-Zero | other RP2040 boards work after changing pin numbers |
| WS2812 / WS2812B strip, 5 V | 8 to 500 LEDs |
| RX470C-V01 433 MHz receiver | superheterodyne; other receivers with a DATA output also work |
| 433 MHz remote | 24-bit codes, protocol 1 (EV1527 and similar) |
| 5 V power supply | sized for the strip, see [Power](#power) |
| 330 Ω resistor | in the strip data line |
| 1000 µF × 10 V capacitor | recommended, across the strip power |
| ~17.3 cm wire | receiver antenna (¼ wave at 433 MHz) |

### Wiring

| From | To |
|---|---|
| Strip DIN | **GP0** through a 330 Ω resistor |
| Strip +5V | +5 V of an external power supply (**not the board's USB!**) |
| Strip GND | PSU GND **and** board GND (common ground) |
| RX470C VCC | board **3V3** (**not 5V!**) |
| RX470C GND | GND |
| RX470C DATA | **GP2** (either DATA pin, they are tied together on the receiver) |
| RX470C ANT | ~17.3 cm wire |

Notes:

- **The receiver runs from 3.3 V** so its DATA output stays within the RP2040's 3.3 V limit. Powered from 5 V, it would put 5 V on GP2.
- Place the **330 Ω resistor** close to the strip. It damps reflections on the data line and protects the first LED.
- **Common ground is required.** Without it the strip shows random colors or does not work at all.
- GP0 outputs 3.3 V logic. Most WS2812B strips accept it directly. If the first LED is unstable, add a level shifter (e.g. 74AHCT125) or shorten the wire between board and strip.
- The board is powered over USB. You can also power it from the same PSU through the 5V pin, but then do not connect USB at the same time unless you know the board has a protection diode.

### Power

One WS2812 LED draws about 60 mA at full white:

| LEDs | Maximum current (white, 255) |
|---|---|
| 64 | ~3.8 A |
| 150 | ~9 A |
| 300 | ~18 A |
| 500 | ~30 A |

Real current is much lower: the start-up brightness is 10 of 255, and effects rarely light the whole strip white. Still choose a PSU with margin. For long strips (from ~150 LEDs) feed +5 V and GND at several points, or colors will drift to yellow/red toward the end because of voltage drop.

### Flashing

1. Install the [Arduino IDE](https://www.arduino.cc/en/software).
2. Add the Earle Philhower core: *File → Preferences → Additional boards manager URLs*:
   ```
   https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json
   ```
   Then *Tools → Board → Boards Manager* → install **Raspberry Pi Pico/RP2040/RP2350**.
3. Install the libraries with the *Library Manager*:
   - **Adafruit NeoPixel**;
   - **rc-switch** (by sui77).

   `EEPROM` ships with the core.
4. Select the **Waveshare RP2040 Zero** board.
5. Open `rp2040-ws2812-controller.ino` and upload. If the board is not detected, hold BOOT, plug in USB and release the button: the board appears as a drive and the upload goes through.

### Sketch settings

Constants at the top of `rp2040-ws2812-controller.ino`:

| Constant | Default | Purpose |
|---|---|---|
| `STRIP_PIN` | `0` | strip data pin |
| `STRIP_COUNT` | `64` | strip length until it is set in setup mode |
| `MAX_LEDS` | `500` | maximum length (memory is allocated for it) |
| `BRIGHTNESS` | `10` | brightness on first start, 0..255 |
| `DITHER` | `0` | temporal dithering: 1 = on, 0 = off |
| `MIN_LEVEL` | `0.35` | pixels dimmer than this fraction of a step are turned off (clean tail ends) |
| `FRAME_US` | `5000` | frame time in µs (5000 = 200 fps) |
| `XFADE_MS` | `1500` | crossfade between effects |
| `AUTO_MS` | `30000` | auto-cycle period on first start |
| `FADE_MS` | `500` | power on/off fade |
| `LONG_MS` | `1000` | BOOT hold to toggle auto-cycle |
| `SETUP_MS` | `5000` | BOOT hold to enter and leave setup mode |
| `DOUBLE_MS` | `400` | double-press window |
| `SETUP_LEVEL` | `40` | brightness in length setup mode |
| `RF_PIN` | `2` | receiver data pin |
| `RF_GAP_MS` | `200` | gap between packets after which a press counts as new |
| `RF_REPEAT_MS` | `150` | auto-repeat step for Bright± / Speed± while held |
| `RF_*` | `0xD1001`… | remote button codes |

If colors are swapped (e.g. green instead of red), replace `NEO_GRB` with `NEO_RGB` in the `strip` declaration.

#### Using your own remote

The codes in the sketch come from one specific remote. To use another one, open the Serial Monitor (115200) and press its buttons. For each unknown code the sketch prints a line like

```
Remote: unknown code 0xA1B2C3
```

Put these codes into `RF_ONOFF`, `RF_LIGHT`, `RF_MODE_UP` and the other `#define`s. Only 24-bit codes are accepted.

### Controls

#### 433 MHz remote

| Button | Action |
|---|---|
| **ON/OFF** | fade the strip off / on. Turning off saves the settings to flash |
| **Light** | toggle auto-cycle; in single-color mode, return to the general effects |
| **Mode+** | next effect (in single-color mode, next single-color effect) |
| **Mode−** | previous effect (in single-color mode, previous single-color effect) |
| **Bright+** / **Bright−** | brightness ×1.2 / ÷1.2 per step; hold for smooth change |
| **Speed+** / **Speed−** | speed ×1.15 / ÷1.15 per step (0.05…10); hold for smooth change |
| **100%** | enter single-color mode; further presses select the next of 16 base colors |
| **50%** | enter single-color mode; further presses select the next of 10 shades |
| **25%** | steady light in the selected shade |

Any button except ON/OFF turns a dark strip back on.

#### On-board BOOT button

| Action | Result |
|---|---|
| short press | next effect |
| hold 1…5 s and release | toggle auto-cycle |
| hold 5 s | length setup mode (you can release when the strip flashes blue) |

#### Single-color mode

The whole strip glows in the selected color or runs a single-color effect.

- **Base colors (16)**: red, orange, amber, yellow, lime, green, mint, turquoise, cyan, sky blue, blue, violet, purple, crimson, pink, white.
- **Shades (10)**: from saturated to pastel; for white, color temperature from warm to cool. Changing the base color resets the shade to the first one.
- **Effects (20)**, cycled with Mode±: breathing, blink, wave, comet, dual comets, scanner, glow, twinkling stars, sparks, fill, chase, center pulse, candle, meteor rain, heartbeat, shimmer, lava, drops, stripes, flashes. Steady light is not part of this cycle; use the **25%** button.

Color and shade changes are smooth, and the effect keeps running. Auto-cycle does not work in single-color mode. **Light** returns to the last general effect.

#### Strip length setup mode

1. Hold **BOOT** for 5 seconds. The strip flashes blue three times and the on-board LED turns white.
2. The first K LEDs are lit: the last one green, every 10th yellow (for easy counting), the rest dim white.
3. Adjust until the green LED is the last one on your strip:
   - BOOT press: +1 LED;
   - BOOT double press: −1 LED;
   - **Speed+** / **Speed−** on the remote: +1 / −1, hold for fast change.
4. Hold **BOOT** for 5 seconds. The strip flashes green twice and the length is saved to flash.

Minimum length is 8 LEDs (effects are not designed for fewer), maximum is `MAX_LEDS` (500).

#### Serial Monitor

115200 baud, line ending "New Line" (with "No line ending" a command runs 100 ms after the last character).

| Command | Action |
|---|---|
| `12` | effect #12 (1…149) |
| `fire` | first effect whose name contains this text (lowercase, as in the [list](#список-эффектов--effect-list)) |
| `n` / `p` | next / previous effect |
| `s 1.5` | speed (0.05…10, 1 = normal) |
| `b 40` | brightness (0…255) |
| `a` | toggle auto-cycle |
| `a 20` | auto-cycle every 20 s (1…3600) and turn it on |
| `l` | effect list (`>` marks the current one) |
| `i` | current settings |
| `h` or `?` | help |

The sketch also prints the current effect, brightness, speed, color, and unknown remote codes. All messages are in English.

### On-board LED

| Mode | On-board LED color (GP16) |
|---|---|
| general effects | hue depends on the effect number (around the color wheel from #1 to #149) |
| single-color mode | selected color |
| length setup | white |

On every received remote command the on-board LED goes dark for 100 ms (`BLINK_MS`) and then returns to its color.

### Saved settings

Flash stores the effect, brightness, speed, auto-cycle state and period, strip length, and single-color mode (color, shade, effect).

Settings are written **only** when:

- the strip is turned off with the remote's **ON/OFF** button;
- length setup mode is finished.

If you cut power without turning the strip off with ON/OFF first, recent changes are lost. Flash is written only when settings actually changed.

### Troubleshooting

| Problem | What to check |
|---|---|
| strip is dark or flickers random colors | common ground between board and strip; DIN rather than DOUT; resistor in the data line |
| colors are swapped | `NEO_GRB` → `NEO_RGB` |
| colors turn yellow toward the end | voltage drop: feed power at several points |
| remote does nothing | receiver on 3V3, DATA wire on GP2, antenna; if Serial shows "Remote: unknown code", replace the `RF_*` codes |
| only part of the strip lights up | set the length in setup mode |
| settings are not kept | turn the strip off with ON/OFF before cutting power |

---

## Список эффектов / Effect list

Номер — для команды Serial и для понимания порядка переключения Mode± / BOOT. Название из скетча (английское) выводится в Serial Monitor и используется для поиска эффекта по названию.

The number is used by the Serial command and shows the Mode± / BOOT order. The sketch name is printed in the Serial Monitor and is what the Serial name search matches.

| № | Name (sketch) | Название |
|---|---|---|
| 1 | rainbow | радуга |
| 2 | soft wipe | мягкая заливка |
| 3 | breathing | дыхание |
| 4 | comet | комета |
| 5 | scanner | сканер |
| 6 | twinkle | мерцание |
| 7 | fire | огонь |
| 8 | ocean | океан |
| 9 | plasma | плазма |
| 10 | lava | лава |
| 11 | dual comets | встречные кометы |
| 12 | theater chase | театральная гирлянда |
| 13 | color cycle | смена цвета |
| 14 | rainbow wave | радужная волна |
| 15 | double rainbow | двойная радуга |
| 16 | rainbow from center | радуга из центра |
| 17 | gradient | градиент |
| 18 | sunset | закат |
| 19 | forest | лес |
| 20 | aurora | северное сияние |
| 21 | ice | лёд |
| 22 | pastel | пастель |
| 23 | warm & cool white | тёплый и холодный белый |
| 24 | police | полиция |
| 25 | heartbeat | сердцебиение |
| 26 | candle | свеча |
| 27 | meteor rain | метеоритный дождь |
| 28 | bouncing balls | прыгающие мячи |
| 29 | sinelon | синусоиды |
| 30 | juggle | жонглирование |
| 31 | confetti | конфетти |
| 32 | starry sky | звёздное небо |
| 33 | snow | снег |
| 34 | thunderstorm | гроза |
| 35 | running waves | бегущие волны |
| 36 | interference | интерференция |
| 37 | raindrops | капли |
| 38 | fireworks | салют |
| 39 | pendulums | маятники |
| 40 | tide | прилив |
| 41 | caterpillar | гусеница |
| 42 | breathing wave | волна дыхания |
| 43 | color segments | цветные сегменты |
| 44 | kaleidoscope | калейдоскоп |
| 45 | matrix | матрица |
| 46 | christmas lights | новогодняя гирлянда |
| 47 | lava lamp | лавовая лампа |
| 48 | color noise | цветной шум |
| 49 | center pulses | импульсы из центра |
| 50 | rainbow with glitter | радуга с блёстками |
| 51 | rainbow comet | радужная комета |
| 52 | fire comet | огненная комета |
| 53 | ice comet | ледяная комета |
| 54 | round dance | хоровод |
| 55 | chase | вдогонку |
| 56 | converging comets | сходящиеся кометы |
| 57 | fireflies | светлячки |
| 58 | bubbles | пузыри |
| 59 | sparkler | бенгальский огонь |
| 60 | collision | столкновение |
| 61 | stack | стопка |
| 62 | ping-pong | пинг-понг |
| 63 | traffic light | светофор |
| 64 | lighthouse | маяк |
| 65 | dna helix | спираль днк |
| 66 | radar | радар |
| 67 | waves from center | волны из центра |
| 68 | waterfall | водопад |
| 69 | color rain | цветной дождь |
| 70 | blooms | бутоны |
| 71 | shimmer | переливы |
| 72 | sun | солнце |
| 73 | moon | луна |
| 74 | dawn | рассвет |
| 75 | chameleon | хамелеон |
| 76 | jellyfish | медуза |
| 77 | electricity | электричество |
| 78 | train | поезд |
| 79 | equalizer | эквалайзер |
| 80 | border | граница |
| 81 | checkerboard | шахматка |
| 82 | surf | прибой |
| 83 | embers | угли |
| 84 | disco | дискотека |
| 85 | beacon | мигалка |
| 86 | running light | бегущий огонёк |
| 87 | rainbow fill | радужное заполнение |
| 88 | starfall | звездопад |
| 89 | tropics | тропики |
| 90 | neon | неон |
| 91 | autumn | осень |
| 92 | spring | весна |
| 93 | candy | леденец |
| 94 | cyberpunk | киберпанк |
| 95 | desert | пустыня |
| 96 | deep sea | глубина |
| 97 | blue fire | синее пламя |
| 98 | twin fire | огонь с двух сторон |
| 99 | twinkling rainbow | мерцающая радуга |
| 100 | rainbow comets | радужные кометы |
| 101 | watercolor | акварель |
| 102 | oil film | бензиновая плёнка |
| 103 | peacock | павлин |
| 104 | flamingo | фламинго |
| 105 | mirage | мираж |
| 106 | volcano | вулкан |
| 107 | rainbow scanner | радужный сканер |
| 108 | prism | призма |
| 109 | stained glass | витраж |
| 110 | mosaic | мозаика |
| 111 | berries | ягоды |
| 112 | lagoon | лагуна |
| 113 | dusk | сумерки |
| 114 | galaxy | галактика |
| 115 | nebula | туманность |
| 116 | gems | драгоценности |
| 117 | caramel | карамель |
| 118 | jelly | мармелад |
| 119 | rainbow pulse | радужный пульс |
| 120 | rainbow stripes | радужные полосы |
| 121 | zebra | зебра |
| 122 | contrast | контраст |
| 123 | roller coaster | американские горки |
| 124 | swing | качели |
| 125 | metronome | метроном |
| 126 | newton's cradle | маятник ньютона |
| 127 | chain reaction | цепная реакция |
| 128 | puzzle | пазл |
| 129 | color fronts | цветовые фронты |
| 130 | pulsar | пульсар |
| 131 | supernova | сверхновая |
| 132 | bioluminescence | биолюминесценция |
| 133 | phosphor | фосфор |
| 134 | snake | змейка |
| 135 | two snakes | две змейки |
| 136 | ribbons | ленты |
| 137 | moire | муар |
| 138 | retro | ретро |
| 139 | lanterns | фонарики |
| 140 | celebration | праздник |
| 141 | acid | кислота |
| 142 | laser show | лазерное шоу |
| 143 | rainbow breath | дыхание радуги |
| 144 | city lights | огни города |
| 145 | mercury | ртуть |
| 146 | cotton candy | сахарная вата |
| 147 | witch fire | колдовское пламя |
| 148 | spinning top | волчок |
| 149 | beat | биение |

### Одноцветные эффекты / Single-color effects

| № | Name (sketch) | Название | Кнопка / Button |
|---|---|---|---|
| 0 | steady light | ровный свет | 25% |
| 1 | breathing | дыхание | Mode± |
| 2 | blink | моргание | Mode± |
| 3 | wave | волна | Mode± |
| 4 | comet | комета | Mode± |
| 5 | dual comets | встречные кометы | Mode± |
| 6 | scanner | сканер | Mode± |
| 7 | glow | сияние | Mode± |
| 8 | twinkling stars | мерцание звёзд | Mode± |
| 9 | sparks | искры | Mode± |
| 10 | fill | заполнение | Mode± |
| 11 | chase | бегущие огни | Mode± |
| 12 | center pulse | пульс из центра | Mode± |
| 13 | candle | свеча | Mode± |
| 14 | meteor rain | метеоритный дождь | Mode± |
| 15 | heartbeat | сердцебиение | Mode± |
| 16 | shimmer | переливы | Mode± |
| 17 | lava | лава | Mode± |
| 18 | drops | капли | Mode± |
| 19 | stripes | полосы | Mode± |
| 20 | flashes | вспышки | Mode± |
