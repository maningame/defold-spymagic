<p align="center">
  <img alt="SpyMagic for Defold" src=".github/media/banner.png" width="100%">
</p>

<p align="center">
  <a href="https://github.com/maningame/defold-spymagic/releases"><img alt="Release" src="https://img.shields.io/github/v/release/maningame/defold-spymagic?style=flat-square&label=release&color=FFD100"></a>
  <img alt="Defold 1.14.1+" src="https://img.shields.io/badge/Defold-1.14.1%2B-111314?style=flat-square">
  <img alt="Android, iOS, HTML5, macOS, Windows, Linux" src="https://img.shields.io/badge/platform-Android%20%7C%20iOS%20%7C%20HTML5%20%7C%20macOS%20%7C%20Windows%20%7C%20Linux-111314?style=flat-square">
  <img alt="MIT" src="https://img.shields.io/badge/license-MIT-111314?style=flat-square">
</p>

<p align="center"><a href="README.md">English</a> · <b>Русский</b></p>

Аналитика [SpyMagic](https://spymagic.pro) для Defold. События ждут в очереди, которая лежит на диске, и уходят
пачками из самого расширения, а не из скрипта. Выгрузка сцены, закрытое приложение и закрытая вкладка браузера
ничего не теряют, а несостоявшаяся пачка уходит позже.

| | |
|---|---|
| Сервер | SpyMagic `track/`, формат 1 |
| Defold | 1.14.1 и новее |
| Платформы | Android, iOS, HTML5, macOS, Windows, Linux |
| Зависимости | нет |

## Подключение

В `game.project` → **Project → Dependencies**, затем **Project → Fetch Libraries**:

```ini
https://github.com/maningame/defold-spymagic/archive/refs/tags/1.0.2.zip
```

## Быстрый старт

```lua
-- В скрипте, который живёт всю сессию, например в бутстрапе
spymagic.init({ uuid = device_uuid, platform = 16 })

spymagic.track("level_up", { level = 5 })
spymagic.register(user_id, { name = name }) -- новый игрок, уходит сразу
spymagic.auth(user_id)                      -- вернувшийся, уходит сразу
```

`device_uuid` — идентификатор установки, uuid RFC 4122 версий 1–5. Остальные сервер молча не записывает, поэтому
`init` их не принимает.

## Настройка

`game.project`, раздел `[spymagic]` (в редакторе — SpyMagic):

| Ключ | По умолчанию | |
|---|---|---|
| `token` | | Mig-Token игры из настроек проекта SpyMagic. Обязателен |
| `url` | `https://spymagic.pro/track/` | |
| `cookies` | `1` | HTML5: слать cookie. Cookie `mig_uid` склеивает одного игрока между играми; на сайтах с окном согласия выключите |

В HTML5 скрипт страницы расширение добавляет в шаблон движка само. Чтобы считать заходы, которые не дошли до игры,
запустите SpyMagic на странице до движка. Тогда `init` уходит сразу, а события страницы ждут в той же очереди, что и
события игры.

```html
<script>
  spymagic.start({ uuid: my_uuid, platform: 16 })
  spymagic.track("page_open", { from: location.search })
</script>
```

Игра потом передаёт в `spymagic.init` тот же uuid, и второй `init` не уходит. Окно согласия на странице вызывает
`spymagic.set_consent(spymagic.CONSENT_DENIED)` там же.

## API

| Функция | Что делает |
|---|---|
| `spymagic.init(options)` | Запуск и событие `init`. `uuid` (обязателен), `platform` 0–127, `user_id`, `consent`, `detail` (поля init), `send_init`, `cookies`, `storage` (файл очереди), `url`, `token` |
| `spymagic.track(event, [detail], [urgent])` | Событие в очередь; `urgent` отправляет очередь сразу |
| `spymagic.register(user_id, [detail])` | Новый игрок: заводит профиль на сервере, уходит сразу |
| `spymagic.auth(user_id, [detail])` | Вернувшийся игрок, уходит сразу |
| `spymagic.set_user(user_id)` | user id следующих событий, 0 после выхода |
| `spymagic.set_platform(platform)` | Платформа следующих событий |
| `spymagic.set_consent(consent)` | `CONSENT_GRANTED` (по умолчанию), `CONSENT_PENDING` (только в памяти) или `CONSENT_DENIED` (очередь стирается) |
| `spymagic.set_enabled(enabled)` | Выключатель игры: тестовые сборки, флаг вашего сервера |
| `spymagic.flush()` | Отправить всё сейчас, например перед `sys.reboot` |
| `spymagic.set_listener(listener)` | `function(self, kind, info)` для проблем, которые стоит записать в лог |
| `spymagic.get_stats()` | `started`, `queued`, `in_flight`, `sent`, `dropped`, `failures`, `retry_in`, `last_status` |

- Вызовы не бросают ошибок: возвращают `false` и причину.
- Подсказки редактора: `spymagic/api/spymagic.script_api`. Все вызовы на одном экране: `example/`.

## Как устроено

- **Проверка до очереди.** Имя события, размер и UTF-8 полей, uuid — всё, что сервер отбросил бы молча или вместе со
  всей пачкой. Поля кодируются в JSON сразу, поэтому правка таблицы после вызова событие не меняет.
- **Пачки.** До 30 событий и 60 КБ, один запрос за раз. Пачка уходит, когда набралась, через 30 с, при уходе
  приложения в фон и скрытии вкладки и сразу — для срочных событий.
- **Повторы.** Нет сети, таймаут и 503 — повтор через 5 с, пауза удваивается до 5 мин. Остальные 5xx — 5 попыток,
  потом пачка выбрасывается с отчётом; 4xx выбрасываются с отчётом; 401 останавливает отправку до следующего запуска.
- **Диск.** Android, iOS и ПК держат очередь в файле рядом с сохранениями игры, HTML5 — в `localStorage`, ключ на
  вкладку. Вкладка, закрытая без сети, оставляет очередь следующей.
- **Запросы.** Нативные платформы шлют из своего потока через TLS-сокеты движка, HTML5 — `fetch` с `keepalive`,
  такой запрос переживает закрытую вкладку.

Все правила и протокол сервера: [SPEC.md](SPEC.md).

```lua
spymagic.set_listener(function(self, kind, info)
  -- invalid_event, queue_overflow, rejected, server_error, unauthorized, storage_error
  print("spymagic", kind, info.count, info.message)
end)
```

Отчёт о каждом виде приходит на 1-й, 10-й, 100-й… случай за запуск.

## Тесты

- `test/host.sh` собирает ядро и всё расширение на Linux, движок и сеть подменены заглушками (`test/host_sdk.h`;
  кодировщик JSON — `lua_cjson.c` из Defold 1.14.1: он был в движке до 1.14.2, где его сменил свой, отвергающий те же
  значения). Прогоняет 208 проверок ядра и 164 проверки Lua-API
  под Lua 5.1 и LuaJIT, потом то же под ASan и UBSan, и ещё раз Lua-API на объявлении расширения и событиях
  приложения из Defold 1.14.1.
- `test/e2e.sh` добавляет скрипт страницы в node (46 проверок) и гоняет пример против заглушки сервера
  (`tools/mock_server.js`) на Linux без окна и в headless Chromium (33 проверки): очередь без сети, закрытые
  вкладки, отсутствие дублей. Проверено на Defold 1.14.1 и 1.14.2 под Linux и в HTML5; сборки Android, iOS и Windows
  компилируются.

## Лицензия

MIT © Maningame. Сделано в [Maningame](https://github.com/maningame).

<sub>Android robot in the banner is reproduced from work created and shared by Google, CC BY 3.0. HTML5 logo in the banner by W3C, CC BY 3.0.</sub>
