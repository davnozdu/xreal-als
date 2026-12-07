# xreal-als — Camera Ambient Light Sensor for XREAL One Pro

Превращает модульную камеру **Sony IMX681 (XREAL Eye)** на очках **XREAL One Pro** в сверхэкономичный импульсный датчик освещённости (ALS) для автоматической регулировки яркости micro-OLED дисплеев (Sony ECX348).

> На плате XREAL One Pro нет отдельного фотодиода (ALS) — датчик приближения `iqs323` (`/dev/cap_sensor`) ёмкостный и определяет только факт ношения очков. Поэтому для измерения освещённости используется камера IMX681 в коротком импульсном режиме, а датчик приближения отвечает за энергосбережение при снятии очков.

---

## Как это работает и почему это выгодно по батарее

- **Импульсный опрос (`src/xreal_als.c`):** отдельный компактный бинарник (~18 КБ) с чистым `/dev/binder` и MMZ.
  - Перед запуском камеры проверяет `sys.bsp.cam_plug_status == "plug_in"` — на очках без XREAL Eye сразу выходит с нулевым расходом.
  - Берёт **1 несжатый кадр** `1280×720` (`NRRgbCameraInitSetCompression(0)` — видеокодек VENC не включается).
  - Считает среднюю яркость Y-плоскости по разреженной сетке `16×16` (< 5 мкс CPU) и берёт реальные `exp_ns` и `gain` из метаданных кадра IMX681:
    $$\text{lux} = \frac{Y_{\text{mean}}}{\text{exp\_ms} \times (\text{gain} / 256)}$$
  - Маппит $\log_2(\text{lux})$ в целевую яркость OLED `100..500` (20%..100%), гасит камеру (`camera_pwr=lo`) и завершается.
- **Патч `libcamera_service.so` (`patch_camera_service.py`, всего 8 байт):**
  1. `0x28d9c` (`Stream::runtime`): `bl camera_led_on` → `nop` — отключает автовключение светодиода `cam_led` при замерах (ручной `NRLedSetEnable(1)` продолжает работать).
  2. `0x2c10c` (`Stream::processor_looper`): `mov w2, #15` → `mov w2, #2` — убирает сброс первых 15 кадров (500 мс впустую) при старте стрима.
- **Энергобаланс (замерено на живых очках):**
  - Время активной камеры на одну пробу: **~396 мс** (вместо ~865 мс в стоке, **-54% энергии**).
  - Опрос раз в 25 с при надетых очках → **~6–8 мВт** в среднем (**0 мВт**, когда очки сняты).
  - Снижение яркости пары micro-OLED в помещении/вечером с 100% до 30–50% экономит **250–500 мВт** (выигрыш в 30–60×).

---

## Сборка

Требуется [Zig](https://ziglang.org/) (для кросс-компиляции `aarch64-linux-gnu.2.17`):

```sh
./build.sh
# -> dist/xreal_als (~18 KB)
```

---

## Установка на очки

### 1. Скопировать `xreal_als` и автозапуск демона (`S52-alsd`)
```sh
scp dist/xreal_als root@169.254.1.1:/usrdata/opt/bin/xreal_als
scp S52-alsd root@169.254.1.1:/usrdata/opt/init.d/S52-alsd
ssh root@169.254.1.1 'chmod +x /usrdata/opt/bin/xreal_als /usrdata/opt/init.d/S52-alsd && nohup /usrdata/opt/bin/xreal_als --daemon >/dev/null 2>&1 &'
```

В режиме `--daemon` процесс висит в памяти с 0% CPU на UNIX-сокете `/tmp/xreal_als.sock` с уже открытым Binder IPC (экономит ~70 мс на каждом замере). Кадры обрабатываются только в RAM (буфер VB освобождается сразу) и никогда не сохраняются на диск. Также поддерживается разовый CLI-запуск `/usrdata/opt/bin/xreal_als` для ручной проверки.

### 2. (Опционально, но рекомендуется) Пропатчить `/lib/libcamera_service.so`
```sh
# 1. Бэкап оригинала
ssh root@169.254.1.1 '[ -f /lib/libcamera_service.so.orig ] || cp -a /lib/libcamera_service.so /lib/libcamera_service.so.orig'
scp root@169.254.1.1:/lib/libcamera_service.so.orig ./libcamera_service.so.orig

# 2. Патч
python3 patch_camera_service.py libcamera_service.so.orig -o libcamera_service.so.patched

# 3. Атомарная замена (не перезаписывать поверх!) + перезагрузка
scp libcamera_service.so.patched root@169.254.1.1:/lib/libcamera_service.so.new
ssh root@169.254.1.1 'chmod 755 /lib/libcamera_service.so.new && mv /lib/libcamera_service.so.new /lib/libcamera_service.so && sync'
# Затем перезагрузить очки (/usrdata/opt/xreboot.sh)
```

---

## Интеграция с `xreal-launcher`

В [`xreal-launcher`](https://github.com/davnozdu/xreal-launcher) (`src/hw.c`):
- **Стартовый предзамер:** сразу после загрузки (даже пока очки ещё не надеты).
- **Надевание (`сняты → надеты`):** свежий замер через 500 мс после надевания.
- **Снятые очки:** камера не запускается (работает только датчик приближения `hw_is_worn()`).
- **Надетые очки:** фоновый опрос раз в 25 с с гистерезисом (±30) и плавным шагом (±40 / 250 мс); электрохромные линзы (EC) не трогаются.
- **Переключатель `Auto Brightness (ON/OFF)`** (по умолчанию `ON`) доступен и в `@settings`, и в `DP MENU`.
- Последний замер пишется в `/tmp/als.log`.
