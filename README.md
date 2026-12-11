# Лабораторная работа № 5. Веб-интерфейс регистратора

Регистратор температуры на C++17 с хранением в SQLite, HTTP-сервером на сокетах и веб-приложением.

## Состав

- `main.cpp` — запуск, цикл чтения порта, HTTP-поток
- `serial.cpp/.hpp` — переносимый последовательный порт (из ЛР4)
- `decoder.hpp` — разбор строк (из ЛР4)
- `database.cpp/.hpp` — SQLite: схема, транзакции, выборки
- `http.cpp/.hpp` — сокеты, ограниченный HTTP/1.1, маршруты
- `web/index.html`, `web/app.js` — клиентское приложение
- `simulator.cpp` — имитатор 20 измерений
- `third_party/sqlite/` — SQLite amalgamation 3.46.1
- `CMakeLists.txt`

## База данных

Файл по умолчанию: `temperature.db`

| Таблица        | Назначение                         | Срок хранения              |
|----------------|------------------------------------|----------------------------|
| measurements   | Сырые измерения                    | Последние 24 часа          |
| hour_stats     | Сумма и count за час UTC           | Скользящий календарный месяц |
| day_stats      | Сумма и count за сутки UTC         | С 1 января текущего года   |
| latest         | Последнее измерение (одна строка)  | До замены                  |

Порог устаревания текущего значения: **10 секунд** (`stale`).

## HTTP API

Сервер: `127.0.0.1:8080`

| GET              | Результат                                      |
|------------------|------------------------------------------------|
| `/`              | `index.html`                                   |
| `/app.js`        | скрипт веб-приложения                          |
| `/api/current`   | `{"temperature":…,"measured_at":…,"stale":…}` |
| `/api/history?from=&to=&step=` | строки и среднее (`raw`/`hour`/`day`) |

Успешные и ошибочные ответы API — JSON. Ошибка: `{"error":"…"}`.

## Сборка

### Linux

```bash
sudo apt install g++ cmake
cmake -S . -B build
cmake --build build -j
```

### Windows (MSVC)

Developer Command Prompt:

```bat
cmake -S . -B build
cmake --build build --config Release
```

### MSYS2 UCRT64 / MinGW

Каталог без кириллицы, например `C:/lab5`:

```bash
export PATH="/ucrt64/bin:$PATH"
cmake -S . -B build-mingw -G "MinGW Makefiles"
cmake --build build-mingw -j 2
```

## Запуск

Сначала создайте виртуальную пару портов.

**Linux (socat):**

```bash
socat -d -d pty,raw,echo=0 pty,raw,echo=0
# скопируйте /dev/pts/N
./build/logger --port /dev/pts/3 --db temperature.db --http-port 8080 --web web
./build/simulator /dev/pts/4
```

**Windows:** пара COM5 ↔ COM6, затем:

```bat
.\build\Release\logger.exe --port COM5 --db temperature.db --http-port 8080 --web web
.\build\Release\simulator.exe COM6
```

Откройте в браузере: http://127.0.0.1:8080/

Проверка API:

```bash
curl -i http://127.0.0.1:8080/api/current
curl -i "http://127.0.0.1:8080/api/history?from=1&to=2&step=raw"
```

## Замечания

1. Один процесс владеет одним концом COM/tty.
2. При переводе системных часов назад запись останавливается.
3. Сырые данные — 24 ч; часовые — календарный месяц UTC; суточные — с 1 января UTC.
4. Интервал `[from, to)`: from включён, to исключён.
5. Лимит ответа history — 5000 строк (при 5001 → HTTP 422).
6. SQLite amalgamation: версия 3.46.1 (файл `third_party/sqlite/sqlite3.c`).
