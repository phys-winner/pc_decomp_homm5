"""Build the Android port's UI override archive; never edit game archives.

The game's options pages are data (UI/uiconsts.(UIGameConstsH5).xdb): each
option names a console variable. The override adds the port's settings as
native scrollers bound to the port's variables (android/host/port_settings.c):

    Additional: render scale, interface scale, frame limit, camera sensitivity

and makes the tooltip delay's "Standard" value instant. Texts are UTF-16
files beside the game's own (UI/Consts/GameOptions/Port*). The archive is
a .pak in the overlay's data folder. H5 resolves duplicate resources by ZIP
entry date; copied income windows barely outrank the originals so newer mods win.
"""
import hashlib
import json
import math
from contextlib import ExitStack
from datetime import datetime, timedelta
from pathlib import Path
import re
import struct
import zipfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
PAK_NAME = "z_homm5_android_ui.pak"
ZIP_DATE = (2026, 10, 21, 0, 0, 0)
UICONSTS = "UI/uiconsts.(UIGameConstsH5).xdb"
TEXTS = "Consts/GameOptions"

# (id, variable, after option id, name, tooltip, low label, high label, values, default index)
OPTIONS = (
    ("port_render_scale", "port_render_scale", "ScreenResolution",
     "Масштаб рендера",
     "Разрешение трёхмерной картинки относительно экрана. Меньший масштаб повышает частоту кадров и снижает "
     "чёткость; интерфейс остаётся чётким.",
     "25%", "100%", (0.25, 0.35, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0), 7),
    ("port_ui_scale", "port_ui_scale", "port_render_scale",
     "Масштаб интерфейса",
       "Размер текста, кнопок и панелей. 100% — исходный размер. Большие окна автоматически "
       "уменьшаются до размера экрана. Значение — запрошенный масштаб. В катсценах текст увеличивается "
       "до 150% или до выбранного масштаба, если он выше. Длинные реплики уменьшаются, чтобы поместиться в окне. "
       "Загрузочный экран подбирает масштаб по размеру текста и иллюстрации.",
     "50%", "200%", (0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0), 6),
    ("port_cutout_margin", "port_cutout_margin", "port_ui_scale",
     "Отступ от выреза",
     "Отступ интерфейса от края экрана с вырезом камеры. «Экраны описаний» — только экран героя и обмена, "
     "таверна, найм и описание существ, рынок, гильдия магов и сведения о городе: их страница стоит у края "
     "экрана. «Всегда» — весь интерфейс, включая карту, город, бой, меню и диалоги.",
     "Нет", "Всегда", (0.0, 1.0, 2.0), 1),
    ("port_fps_limit", "port_fps_limit", "port_ui_scale",
     "Частота кадров",
     "Частота экрана, её половина или треть. Меньшее значение снижает нагрузку и расход батареи. "
     "Совпадающие значения объединены; для выбранного предела запрашивается наименьшая подходящая частота экрана.",
     "20", "Экран", (20.0, 30.0, 45.0, 60.0), 3),
    ("port_camera_sensitivity", "port_camera_sensitivity", "adv_camera_mode",
     "Чувствительность камеры",
     "Скорость поворота, приближения и наклона камеры жестами двумя пальцами.",
     "Низкая", "Высокая", (0.5, 0.65, 0.8, 1.0, 1.25, 1.5, 2.0), 3),
    ("port_cursor_offset_x", "port_cursor_offset_x", "port_camera_sensitivity",
     "Курсор: сдвиг по горизонтали",
     "Смещение точки действия относительно пальца в процентах короткой стороны экрана. "
     "Отрицательное значение — влево, положительное — вправо. Применяется к касанию, удержанию и перетаскиванию.",
     "Влево", "Вправо", (-0.2, -0.15, -0.1, -0.05, 0.0, 0.05, 0.1, 0.15, 0.2), 4),
    ("port_cursor_offset_y", "port_cursor_offset_y", "port_cursor_offset_x",
     "Курсор: сдвиг по вертикали",
     "Смещение точки действия относительно пальца в процентах короткой стороны экрана. "
     "Отрицательное значение — вверх, положительное — вниз. У края экрана курсор остаётся внутри поля.",
     "Вверх", "Вниз", (-0.2, -0.15, -0.1, -0.05, 0.0, 0.05, 0.1, 0.15, 0.2), 4),
    ("port_touch_cursor", "port_touch_cursor", "port_cursor_offset_y",
     "Показывать курсор",
     "Показывать игровой курсор, пока палец касается экрана. Действие выполняется в позиции этого курсора, "
     "с учётом заданного смещения. Жесты камеры не перемещают курсор.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_lan_vpn", "port_lan_vpn", "port_touch_cursor",
     "LAN через Tailscale/VPN",
     "Сетевая игра между устройствами, соединёнными Tailscale или другой VPN: поиск игр уходит также на "
     "адреса, заданные в лаунчере, а игра сообщает другим свой адрес VPN. Включайте только когда все "
     "игроки подключаются через VPN.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_console", "port_console", "port_lan_vpn",
     "Консоль игры",
     "Клавиша ~ открывает и закрывает консоль. Удержание шестерёнки на карте открывает читы с кнопкой «Консоль»; "
     "в городе и бою — сразу консоль. Удержание книги приключений также открывает читы для текущей карты. "
     "Короткое касание тремя пальцами возвращает камеру.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_split_hints", "port_split_hints", "port_console",
     "Подсказки деления отрядов",
     "Во время переноса отряда показывать, как выбрать количество воинов вторым пальцем, "
     "и пояснения к зонам быстрого деления.",
     "Выкл.", "Вкл.", (0.0, 1.0), 1),
    ("port_split_zones", "port_split_zones", "port_split_hints",
     "Зоны деления отрядов",
     "При переносе отряда включать верхние зоны деления пополам и по одному воину. "
     "Первый воин отделяется через 1 секунду, следующие — каждые 0,5 секунды. "
     "При отключении зон деление вторым пальцем остаётся доступным.",
     "Выкл.", "Вкл.", (0.0, 1.0), 1),
    ("port_army_actions", "port_army_actions", "port_split_zones",
     "Кнопки разделения армии",
     "Касание или левый клик по отряду показывает над ним три кнопки: отделить одного, половину, "
     "поровну по свободным ячейкам. Команды проверяет сама игра; чужая армия, открытое окно и "
     "занятые несовместимыми существами ячейки не изменяются. По умолчанию выключено; удобно с мышью.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_fast_ai", "port_fast_ai", "port_split_zones",
     "Быстрый ход ИИ",
     "Компьютерные игроки ходят быстрее на больших картах: оценивая цели, ИИ больше не сохраняет "
     "заново таблицу имён объектов карты, копию которой игра тут же отбрасывает. Решения ИИ остаются "
     "теми же. В сетевой игре всегда используется исходный способ.",
     "Выкл.", "Вкл.", (0.0, 1.0), 1),
    ("port_combat_confirm", "port_combat_confirm", "port_split_zones",
     "Подтверждение приказов",
     "Касания и жесты выбирают перемещение, атаку или цель заклинания без расходования хода. "
     "Выбранное действие выполняется отдельной кнопкой подтверждения. "
     "Ожидание и защита своими кнопками выполняются сразу.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_attack_hints", "port_attack_hints", "port_combat_confirm",
     "Подсказки особых атак",
     "Показывать подсказку жеста от своего отряда для рукопашной атаки стрелка "
     "или атаки без возвращения. Касание подсказки скрывает её до следующего подходящего хода.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_combat_fit", "port_combat_fit", "port_ui_scale",
     "Вмещать поле боя",
     "Отдалять боевую камеру и расширять обзор, чтобы поле боя помещалось на экране. "
     "Выключите для исходного приближения камеры. Настройка действует и при расстановке войск.",
     "Выкл.", "Вкл.", (0.0, 1.0), 1),
    ("port_world_filter", "port_world_filter", "port_render_scale",
     "Фильтр игры",
     "Фильтр трёхмерной картинки при уменьшенном масштабе рендера. SGSR 1 масштабирует изображение и повышает резкость за один проход.",
     "Билинейный", "SGSR 1", (0.0, 1.0, 2.0, 3.0), 2),
    ("port_ui_filter", "port_ui_filter", "port_ui_scale",
     "Фильтр интерфейса",
     "OpenGL ES и Vulkan: фильтрация текстур интерфейса — чёткие пиксели, билинейная, бикубическая, FSR 1 или однопроходный SGSR 1. Работает независимо от фильтра игры.",
     "Пиксели", "SGSR 1", (0.0, 1.0, 2.0, 3.0, 4.0), 1),
    ("port_sharpness", "port_sharpness", "port_world_filter",
     "Резкость FSR",
     "Интенсивность адаптивной резкости RCAS после масштабирования игры. Ноль отключает резкость.",
     "0%", "100%", (0.0, 0.25, 0.5, 0.75, 1.0), 1),
    ("port_combat_route", "port_combat_route", "port_attack_hints",
     "Путь и направление атаки",
     "Показывать конечные клетки и движущийся пунктир при выборе действия в бою. "
     "Для атаки с возвращением показываются два встречных направления. "
     "Работает независимо от подтверждения действий.",
     "Выкл.", "Вкл.", (0.0, 1.0), 1),
    ("port_lod_fix", "port_lod_fix", "port_sharpness",
     "Подробные модели на карте",
     "Существа и герои на карте приключений рисуются полными моделями вместо упрощённых LOD-моделей "
     "с ужатыми текстурами, которые игра 2006–2007 годов использовала для экономии памяти. "
     "Действует после перезапуска игры.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_fog", "port_fog", "port_lod_fix",
     "Туман",
     "Туман Direct3D 9, который задают карты и движок: дымка вдали на карте приключений и в бою. "
     "Действует при отрисовке OpenGL ES; DXVK рисует его сам.",
     "Выкл.", "Вкл.", (0.0, 1.0), 1),
    ("port_battle_blur", "port_battle_blur", "port_fog",
     "Плавное размытие входа в бой",
     "Сглаженный вариант эффекта размытия при переходе с карты в бой вместо исходного крупноблочного. "
     "При выключении эффект остаётся исходным.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
    ("port_shadow_fix", "port_shadow_fix", "port_battle_blur",
     "Исправленные тени",
     "Стабилизирует тени при повороте камеры. Выключите, если на устройстве появляются дефекты теней.",
     "Выкл.", "Вкл.", (0.0, 1.0), 0),
)

# "Дополнительные" keeps the interface, network and touch controls; "Доп. графика" holds the
# picture and the effects. Native battle mode disables page zero of a category as a unit, so
# everything a player may change during a battle sits on page one of its category.
GRAPHICS_PICTURE = ("port_render_scale", "port_fps_limit", "port_world_filter", "port_sharpness", "port_ui_filter")
GRAPHICS_EFFECTS = ("port_lod_fix", "port_fog", "port_battle_blur", "port_shadow_fix")
INTERFACE = ("port_ui_scale", "port_cutout_margin", "port_lan_vpn", "port_console", "port_army_actions")

# Native numeric comboboxes store an item index; fractional scales need scrollers.
# The frame rate uses the original resolution widget's string-value path.
KINDS = {"port_fps_limit": "rates",
         "port_touch_cursor": "check", "port_lan_vpn": "check", "port_console": "check", "port_combat_fit": "check",
         "port_split_hints": "check", "port_split_zones": "check", "port_army_actions": "check",
         "port_combat_confirm": "check", "port_attack_hints": "check", "port_combat_route": "check",
         "port_lod_fix": "check", "port_fog": "check", "port_battle_blur": "check", "port_fast_ai": "check",
         "port_shadow_fix": "check",
         "port_world_filter": "combo", "port_ui_filter": "combo", "port_cutout_margin": "combo"}
COMBO_TEMPLATE = "UI/GameOptions/Templates/ComboBox/Combo.(WindowComboBox).xdb"
# The interface scale is a list in every edition. The combobox stores the item index in
# port_ui_scale_item; port_settings.c keeps port_ui_scale (the value, which old profiles hold)
# in step with it. Its items must match port_settings.c:port_ui_items.
UI_SCALE_LIST = "port_ui_scale_item"


def kind(identifier, edition="toe"):
    if identifier == "port_ui_scale":
        return "combo"
    return KINDS.get(identifier, "scroller")


def options(edition="toe"):
    rows = tuple(option for option in OPTIONS if option[0] != "port_combat_fit")
    return tuple(option[:1] + (UI_SCALE_LIST,) + option[2:] if option[0] == "port_ui_scale" else option
                 for option in rows)


def utf16(text):
    return b"\xff\xfe" + text.encode("utf-16-le")


def percent(value):
    return f"{round(value * 100)}%"


def option_xml(option, indent="\t\t\t\t\t\t\t", kind="scroller"):
    identifier, variable, _, _, _, _, _, values, default = option
    folder = f"{TEXTS}/Port_{identifier}"
    t = indent
    widget = {"scroller": "OPTION_SCROLLER", "combo": "OPTION_COMBO_BOX", "rates": "OPTION_COMBO_BOX",
              "check": "OPTION_CHECK_BOX"}[kind]
    lines = [f"{t}<Item>",
             f"{t}\t<ID>{identifier}</ID>",
             f"{t}\t<Type>{widget}</Type>",
             f'{t}\t<NameFileRef href="{folder}/Name.txt"/>',
             f'{t}\t<TooltipFileRef href="{folder}/Tooltip.txt"/>']
    if kind in ("scroller", "combo"):
        lines.append(f"{t}\t<Items>")
        for index, value in enumerate(values):
            lines += [f"{t}\t\t<Item>",
                      f'{t}\t\t\t<NameFileRef href="{folder}/Item{index:02d}.txt"/>',
                      f"{t}\t\t\t<Value>{index if kind == 'combo' else value:g}</Value>",
                      f"{t}\t\t</Item>"]
        lines.append(f"{t}\t</Items>")
    else:
        lines.append(f"{t}\t<Items/>")
    if kind == "rates":
        # "30;60;...": the default item index 1 is 60.
        lines += [f"{t}\t<ItemsGlobalVar>port_fps_items</ItemsGlobalVar>",
                  f"{t}\t<UseItemNameAsValue>true</UseItemNameAsValue>",
                  f"{t}\t<GlobalVar1>port_fps_choice</GlobalVar1>"]
        default = 1
    else:
        lines += [f"{t}\t<ItemsGlobalVar/>",
                  f"{t}\t<UseItemNameAsValue>false</UseItemNameAsValue>",
                  f"{t}\t<GlobalVar1>{variable}</GlobalVar1>"]
        if kind == "check":
            default = int(values[default])
    lines += [f"{t}\t<GlobalVar2/>",
              f"{t}\t<DefaultValue1>{default}</DefaultValue1>",
              f"{t}\t<DefaultValue2>0</DefaultValue2>",
              f"{t}\t<OptionToDisableID/>",
              f"{t}\t<OptionDisableByValue1>0</OptionDisableByValue1>",
              f"{t}\t<OptionToDisableValue1>0</OptionToDisableValue1>",
              f"{t}\t<DisableByCodeGlobalVar/>"]
    if kind == "scroller":
        lines += [f"{t}\t<LabelsFileRef>",
                  f'{t}\t\t<Item href="{folder}/Label00.txt"/>',
                  f'{t}\t\t<Item href="{folder}/Label01.txt"/>',
                  f"{t}\t</LabelsFileRef>"]
    else:
        lines.append(f"{t}\t<LabelsFileRef/>")
    lines += [f"{t}\t<Hide>false</Hide>",
              f"{t}\t<Global>false</Global>",
              f"{t}\t<Group/>",
              f"{t}\t<Preview>false</Preview>",
              f"{t}</Item>"]
    return ("\r\n".join(lines) + "\r\n").encode("utf-8")


def patch_uiconsts(data, edition="toe"):
    # Very High gets twice the linear shadow resolution of High. The engine reads the
    # five quality settings by index. Preserve the rest of the original resource byte for byte.
    atlas = (rb"(<GlobalVarName>gfx_depth_tex_resolution</GlobalVarName>\s*<Values>"
             rb"(?:\s*<Item>\d+</Item>){4}\s*<Item>)1024(</Item>\s*</Values>)")
    data = re.sub(atlas, rb"\g<1>2048\2", data, count=1)
    edition_options = options(edition)
    for option in edition_options:
        if f"<ID>{option[0]}</ID>".encode() in data:
            raise ValueError(f"uiconsts already has {option[0]}")
    end = data.index(b"</Categories>", data.index(b"<GameOptions>"))
    # The native template lays out two pages (columns) per category. The original battle
    # menu disables its whole first page, including an input blocker, so battlefield
    # controls and effects belong to the second pages; render restrictions stay intact.
    graphics = set(GRAPHICS_PICTURE) | set(GRAPHICS_EFFECTS)
    picture = {o[0]: o for o in edition_options if o[0] in GRAPHICS_PICTURE}
    effects = {o[0]: o for o in edition_options if o[0] in GRAPHICS_EFFECTS}
    categories = (
        ("port_additional", "PortAdditional", "PortAdditionalTooltip",
         [("port_interface", "PortInterface", [o for o in edition_options if o[0] in INTERFACE]),
          ("port_controls", "PortControls", [o for o in edition_options
                                             if o[0] not in graphics and o[0] not in INTERFACE])]),
        ("port_graphics", "PortGraphics", "PortGraphicsTooltip",
         [("port_video", "PortVideo", [picture[name] for name in GRAPHICS_PICTURE if name in picture]),
          ("port_effects", "PortEffects", [effects[name] for name in GRAPHICS_EFFECTS if name in effects])]),
    )
    block = b""
    for category_id, name, tooltip, pages in categories:
        block += (f'''<Item>
      <ID>{category_id}</ID>
      <MenuButtonNameFileRef href="Consts/GameOptions/{name}.txt"/>
      <NameFileRef href="Consts/GameOptions/{name}.txt"/>
      <TooltipFileRef href="Consts/GameOptions/{tooltip}.txt"/>
      <Pages>''').encode()
        for identifier, page_name, page in pages:
            block += (f'<Item><ID>{identifier}</ID><NameFileRef href="Consts/GameOptions/{page_name}.txt"/>'
                      f'<TooltipFileRef href="Consts/GameOptions/{tooltip}.txt"/><Options>').encode()
            block += b"".join(option_xml(option, kind=kind(option[0], edition)) for option in page)
            block += b"</Options></Item>"
        block += b"</Pages><Enabled>true</Enabled></Item>"
    data = data[:end] + block + data[end:]
    # The tooltip delay's Standard value: instant (item 0, value 0).
    at = data.find(b"<ID>tooltip_delay</ID>")
    default = re.compile(rb"<DefaultValue1>\d+</DefaultValue1>")
    match = default.search(data, at)
    if at < 0 or not match or match.start() > data.find(b"</Item>\r\n\t\t\t\t\t\t\t<Item>", at):
        raise ValueError("tooltip_delay default not found")
    return data[:match.start()] + b"<DefaultValue1>0</DefaultValue1>" + data[match.end():]


def combo_rows(game_dir, edition="toe"):
    """Keep the discrete filter choices visible without a scrolling list."""
    window = ET.fromstring(source_resource(game_dir, COMBO_TEMPLATE, edition)[0])
    rows = window.find("MaxVisibleRows")
    if rows is None:
        raise ValueError("combobox template lacks MaxVisibleRows")
    rows.text = str(max(int(rows.text), *(len(option[7]) for option in options(edition) if kind(option[0], edition) == "combo")))
    return {COMBO_TEMPLATE: ET.tostring(window, encoding="utf-8", xml_declaration=True)}


def texts(edition="toe"):
    out = {f"UI/{TEXTS}/PortAdditional.txt": utf16("Дополнительные"),
           f"UI/{TEXTS}/PortInterface.txt": utf16("Интерфейс и сеть"),
           f"UI/{TEXTS}/PortControls.txt": utf16("Управление"),
           f"UI/{TEXTS}/PortAdditionalTooltip.txt": utf16("Настройки Android-порта и переход в лаунчер."),
           f"UI/{TEXTS}/PortGraphics.txt": utf16("Доп. графика"),
           f"UI/{TEXTS}/PortVideo.txt": utf16("Изображение"),
           f"UI/{TEXTS}/PortEffects.txt": utf16("Эффекты"),
           f"UI/{TEXTS}/PortGraphicsTooltip.txt": utf16("Графика Android-порта: масштаб и фильтры изображения, "
                                                       "частота кадров и эффекты движка."),
           "UI/PortLauncher.txt": utf16("В лаунчер"),
           "UI/PortLauncherTooltip.txt": utf16("Завершить игру и открыть лаунчер. Сначала сохраните игру."),
           "UI/PortSkipHints.txt": utf16("Пропустить все подсказки"),
           "UI/PortSkipHintsTooltip.txt": utf16("Больше не показывать одноразовые подсказки управления во всех трёх играх."),
           "UI/ExitGameQuestion/Header.txt": utf16("Выход из игры"),
           "UI/ExitGameQuestion/Question.txt": utf16("Завершить игру? Несохранённый прогресс будет потерян.")}
    for identifier, _, _, name, tooltip, low, high, values, _ in options(edition):
        folder = f"UI/{TEXTS}/Port_{identifier}"
        out[f"{folder}/Name.txt"] = utf16(name)
        out[f"{folder}/Tooltip.txt"] = utf16(tooltip)
        out[f"{folder}/Label00.txt"] = utf16(low)
        out[f"{folder}/Label01.txt"] = utf16(high)
        for index, value in enumerate(values):
            if identifier == "port_fps_limit":
                label = f"{value:g} кадров/с" if value else "Частота экрана"
            elif kind(identifier, edition) == "check":
                label = "Вкл." if value else "Выкл."
            elif identifier == "port_world_filter":
                label = ("Билинейный", "Бикубический", "FSR 1 (EASU + RCAS)", "SGSR 1")[index]
            elif identifier == "port_ui_filter":
                label = ("Чёткие пиксели", "Билинейный", "Бикубический", "FSR 1 (EASU)", "SGSR 1")[index]
            elif identifier == "port_cutout_margin":
                # "Только экраны описаний" wraps in the native 201-wide combobox and shows "Только экраны".
                label = ("Нет", "Экраны описаний", "Всегда")[index]
            else:
                label = percent(value)
            out[f"{folder}/Item{index:02d}.txt"] = utf16(label)
    return out


def resource_archives(edition="toe"):
    from editions import edition_spec
    edition_spec(edition)
    base = ("data/p3c-data.pak", "data/p2-data.pak", "data/p1-data.pak", "data/p0-data.pak", "data/data.pak")
    return (("data/a2p1-data.pak", "data/data.pak") if edition == "toe" else
            ("dataa1/a1p1-data.pak", "dataa1/a1-data.pak", *base) if edition == "hof" else
            ("DataLS/p6-data.pak", "DataLS/p5-data.pak", *base))


def source_resource(game_dir, name, edition="toe"):
    for pak in resource_archives(edition):
        path = Path(game_dir) / pak
        if path.is_file():
            with zipfile.ZipFile(path) as archive:
                if name in archive.namelist():
                    return archive.read(name), Path(pak).name if edition == "toe" else pak
    raise FileNotFoundError(f"{edition}: {name} not found in {game_dir}")


def hof_loading_crest(game_dir, folder):
    """Extract premultiplied crest colors from HoF's gradient-composited DDS."""
    texture_name = "FrontA1.(Texture)"
    original = source_resource(game_dir, folder + texture_name + ".dds", "hof")[0]
    gradient = source_resource(game_dir, folder + "Back.(Texture).dds", "hof")[0]
    for data, width in ((original, 1024), (gradient, 2)):
        if (data[:4] != b"DDS " or struct.unpack_from("<II", data, 12) != (1024, width)
                or struct.unpack_from("<7I", data, 76) != (32, 65, 0, 32, 0xFF0000, 0xFF00, 0xFF)
                or struct.unpack_from("<I", data, 104)[0] != 0xFF000000
                or len(data) != 128 + width * 1024 * 4):
            raise ValueError("unexpected HoF loading DDS layout")
    crest = bytearray(len(original))
    crest[:128] = original[:128]
    for y in range(768):
        bg = gradient[128 + 8 * y:131 + 8 * y]
        start = 128 + y * 4096
        for offset in range(start, start + 4096, 4):
            rgb = original[offset:offset + 3]
            diff = max(abs(c - b) for c, b in zip(rgb, bg))
            if diff <= 3:  # The matte differs from the separate gradient by a few quantization steps.
                continue
            alpha = min(255, 4 * diff)
            for i, (c, b) in enumerate(zip(rgb, bg)):
                crest[offset + i] = max(0, min(alpha, c - (b * (255 - alpha) + 127) // 255))
            crest[offset + 3] = alpha
    name = "PortCrest.(Texture)"
    texture = ET.fromstring(source_resource(game_dir, folder + texture_name + ".xdb", "hof")[0])
    texture.find("DestName").set("href", name + ".dds")
    texture.find("IsDXT").text = "false"
    return {folder + name + ".xdb": ET.tostring(texture, encoding="utf-8", xml_declaration=True),
            folder + name + ".dds": bytes(crest)}


def loading_logo(game_dir, edition="toe"):
    """Keep the original art, scaled above the map description instead of behind it."""
    # Vanilla's 400x600 gryphon occupies only part of its 512x1024 texture.
    art_width, art_height = (400, 600) if edition == "vanilla" else (1024, 768)
    folder = "UI/pwlscreen/"
    name = folder + "Logo.(WindowSimple).xdb"
    original, _ = source_resource(game_dir, name, edition)
    window = ET.fromstring(original)
    for key, value in {"Position/First/x": "0", "Position/First/y": "-144",
                       "Size/First/x": str(art_width * 480 // art_height), "Size/First/y": "480"}.items():
        element = window.find("Placement/" + key)
        if element is None:
            raise ValueError(f"loading logo lacks {key}")
        element.text = value
    shared_name = folder + "Logo.(WindowSimpleShared).xdb"
    original, _ = source_resource(game_dir, shared_name, edition)
    shared = ET.fromstring(original)
    shared.find("Background").set("href", "PortLogo.(BackgroundSimpleScallingTexture).xdb#xpointer(/BackgroundSimpleScallingTexture)")
    background = f'''<?xml version="1.0" encoding="UTF-8"?>
<BackgroundSimpleScallingTexture>
  <ClassTypeID>285694784</ClassTypeID>
  <Texture href="FrontA2.(Texture).xdb#xpointer(/Texture)"/>
  <Color>-1</Color><Size><x>{art_width}</x><y>{art_height}</y></Size>
</BackgroundSimpleScallingTexture>'''.encode("utf-8")
    background = background.replace(b"FrontA2", {"toe": b"FrontA2", "vanilla": b"Front", "hof": b"PortCrest"}[edition])
    members = {shared_name: ET.tostring(shared, encoding="utf-8", xml_declaration=True),
               folder + "PortLogo.(BackgroundSimpleScallingTexture).xdb": background}
    if edition == "hof":
        members.update(hof_loading_crest(game_dir, folder))
    if edition != "toe":
        # Older screens have no ALIGN_SCREEN field. Span the root, then center
        # its original 4:3 content frame; the artwork fits above the captions.
        for axis in ("HorAllign", "VerAllign"):
            window.find("Placement/" + axis + "/First").text = "ERA_CENTER"
            window.find("Placement/" + axis + "/Second").text = "true"
        for path in ("UI/PWLScreen.(WindowScreen).xdb", "UI/PWLScreen.(WindowScreenShared).xdb",
                     folder + "Main.(WindowSimple).xdb", folder + "Main.(WindowSimpleShared).xdb"):
            node = ET.fromstring(source_resource(game_dir, path, edition)[0])
            placement = node.find("Placement")
            is_root = path.startswith("UI/PWLScreen.")
            fill = node.find("Background")
            if path.endswith("Shared).xdb") and is_root and fill is not None and not fill.get("href"):
                # 2.1 replaced the gradient of 1.6/3.1 with its full-screen logo, now a thumbnail.
                fill.set("href", "pwlscreen/Back.(BackgroundSimpleScallingTexture).xdb#xpointer(/BackgroundSimpleScallingTexture)")
            placement.find("HorAllign/First").text = "EPA_MARGIN" if is_root else "ERA_CENTER"
            placement.find("HorAllign/Second").text = "true"
            for margin in ("LowerMargin", "UpperMargin"):
                placement.find(margin + "/First/x").text = "0"
                placement.find(margin + "/Second").text = "true"
            if not is_root:
                placement.find("Position/First/x").text = "0"
                placement.find("Position/Second").text = "true"
                placement.find("Size/First/x").text = "1024"
                placement.find("Size/First/y").text = "768"
                placement.find("Size/Second").text = "true"
            members[path] = ET.tostring(node, encoding="utf-8", xml_declaration=True)
    members[name] = ET.tostring(window, encoding="utf-8", xml_declaration=True)
    return members


def launcher_buttons(game_dir, edition="toe"):
    """Reuse the game's menu button, including its native input and rendering."""
    original, _ = source_resource(game_dir, "UI/GameOptions/Accept.(WindowMSButton).xdb", edition)
    members = {}
    for name, action, parent, x, y, width, centered in (
        ("PortOptionsLauncher", "PortLauncher", "UI/GameOptions/CategoryPanel.(WindowSimpleShared).xdb", 252, 472, 122, False),
        ("PortSkipHints", "PortSkipHints", "UI/GameOptions/CategoryPanel.(WindowSimpleShared).xdb", 390, 472, 234, False),
    ):
        button = ET.fromstring(original)
        button.attrib.pop("ObjectRecordID", None)
        button.find("Name").text = name
        button.find("Visible").text = "true" if centered else "false"
        button.find("Priority").text = "1000"
        button.find("GameMessageReactions").clear()
        button.find("TextFileRef").set("href", f"/UI/{action}.txt")
        button.find("TooltipFileRef").set("href", f"/UI/{action}Tooltip.txt")
        for field, value in {"Position/First/x": x, "Position/First/y": y,
                             "Size/First/x": width, "Size/First/y": 34}.items():
            button.find("Placement/" + field).text = str(value)
        button.find("Placement/Size/Second").text = "true"
        for axis in ("HorAllign", "VerAllign"):
            button.find(f"Placement/{axis}/First").text = "ERA_CENTER" if centered else "EPA_LOW_END"
        for margin in ("LowerMargin", "UpperMargin"):
            button.find(f"Placement/{margin}/Second").text = "false"
        command = button.find("ButtonStates/Item/CommandsOnEnterState/Commands/Item")
        command.set("href", f"/UI/{action}.(UISDirectRunReaction).xdb#xpointer(/UISDirectRunReaction)")
        path = f"UI/{name}.(WindowMSButton).xdb"
        members[path] = ET.tostring(button, encoding="utf-8", xml_declaration=True)
        original, _ = source_resource(game_dir, parent, edition)
        shared = ET.fromstring(members.get(parent, original))
        ET.SubElement(shared.find("Children"), "Item", href=f"/{path}#xpointer(/WindowMSButton)")
        members[parent] = ET.tostring(shared, encoding="utf-8", xml_declaration=True)
        original, _ = source_resource(game_dir, "UI/GameOptions/Accept.(WindowMSButton).xdb", edition)
    # The original 122-wide button paints fixed-size textures even when its window is wider.
    name = "UI/PortSkipHints.(WindowMSButton).xdb"
    button = ET.fromstring(members[name])
    button.find("Shared").set("href", "/UI/PortSkipHints.(WindowMSButtonShared).xdb#xpointer(/WindowMSButtonShared)")
    members[name] = ET.tostring(button, encoding="utf-8", xml_declaration=True)
    shared = ET.fromstring(source_resource(game_dir, "UI/Common/DlgButtons/Button_122_34.(WindowMSButtonShared).xdb", edition)[0])
    shared.attrib.pop("ObjectRecordID", None)
    shared.find("Placement/Size/First/x").text = "234"
    shared.find("Placement/Size/Second").text = "true"
    for layer in shared.findall("VisualStates/Item/*/Background") + shared.findall("VisualStates/Item/*/Foreground"):
        href = layer.get("href", "")
        if not href:
            continue
        original = ET.fromstring(source_resource(game_dir, "UI/Common/DlgButtons/" + href.split("#", 1)[0], edition)[0])
        texture = original.find("Texture").get("href")
        if not texture.startswith("/"):
            texture = "/UI/Common/DlgButtons/" + texture
        path = "UI/" + href.split(".(", 1)[0].replace("Button_122_34", "PortSkipHints") + ".(BackgroundSimpleScallingTexture).xdb"
        layer.set("href", "/" + path + "#xpointer(/BackgroundSimpleScallingTexture)")
        scaled = ET.Element("BackgroundSimpleScallingTexture")
        ET.SubElement(scaled, "ClassTypeID").text = "285694784"
        ET.SubElement(scaled, "Texture", href=texture)
        ET.SubElement(scaled, "Color").text = original.findtext("Color")
        size = ET.SubElement(scaled, "Size")
        # Size is the source texture rectangle; the window supplies the stretched destination.
        ET.SubElement(size, "x").text = "122"
        ET.SubElement(size, "y").text = "34"
        members[path] = ET.tostring(scaled, encoding="utf-8", xml_declaration=True)
    members["UI/PortSkipHints.(WindowMSButtonShared).xdb"] = ET.tostring(shared, encoding="utf-8", xml_declaration=True)
    members["UI/PortLauncher.(UISDirectRunReaction).xdb"] = b'''<UISDirectRunReaction>
      <ClassTypeID>554457792</ClassTypeID><SUIStateBaseFakeField>0</SUIStateBaseFakeField>
      <ReactionForward href="/UI/PortLauncher.(ARSendGameMessage).xdb#xpointer(/ARSendGameMessage)"/>
      <ReactionBackward/></UISDirectRunReaction>'''
    members["UI/PortLauncher.(ARSendGameMessage).xdb"] = b'''<ARSendGameMessage>
      <ClassTypeID>352859136</ClassTypeID><EventName>port_launcher</EventName><IntParam>0</IntParam>
      </ARSendGameMessage>'''
    members["UI/PortSkipHints.(UISDirectRunReaction).xdb"] = members[
        "UI/PortLauncher.(UISDirectRunReaction).xdb"].replace(b"PortLauncher", b"PortSkipHints")
    members["UI/PortSkipHints.(ARSendGameMessage).xdb"] = members[
        "UI/PortLauncher.(ARSendGameMessage).xdb"].replace(b"port_launcher", b"port_skip_hints")
    # Two added categories need two rows; the engine positions them above these anchors.
    menu_rows = ("MenuPanel.(WindowSimple).xdb", "Template.(WindowMSButton).xdb",
                 "Back.(WindowMSButton).xdb")
    if edition in ("toe", "vanilla"):
        menu_rows += ("CombatReplay.(WindowMSButton).xdb",)
    for name in menu_rows:
        path = "UI/GameOptions/" + name
        original, _ = source_resource(game_dir, path, edition)
        window = ET.fromstring(original)
        field = "Size" if name.startswith("MenuPanel.") else "Position"
        y = window.find(f"Placement/{field}/First/y")
        y.text = "327" if field == "Size" else str(int(y.text) + 80)
        if field == "Size":
            # The taller panel takes the main menu's place (gamepad_button): the legacy layouts place
            # it by an absolute top, so keeping the original one pushed its last rows off the canvas.
            window.find("Placement/Position/First/y").text = "-22" if edition == "toe" else "419"
        members[path] = ET.tostring(window, encoding="utf-8", xml_declaration=True)
    path = "UI/GameOptions/MenuPanel.(WindowSimpleShared).xdb"
    original, _ = source_resource(game_dir, path, edition)
    shared = ET.fromstring(original)
    shared.find("Background").set("href", "PortMenu.(BackgroundSimpleScallingTexture).xdb#xpointer(/BackgroundSimpleScallingTexture)")
    members[path] = ET.tostring(shared, encoding="utf-8", xml_declaration=True)
    texture = "/UI/MainMenu2/" + ("SelectCampaign/MenuPanel" if edition == "hof" else "SinglePlayer/SinglePlayerBack")
    members["UI/GameOptions/PortMenu.(BackgroundSimpleScallingTexture).xdb"] = f'''<BackgroundSimpleScallingTexture>
      <ClassTypeID>285694784</ClassTypeID><Texture href="{texture}.(Texture).xdb#xpointer(/Texture)"/>
      <Color>-1</Color><Size><x>328</x><y>{506 if edition == "hof" else 327}</y></Size></BackgroundSimpleScallingTexture>'''.encode()
    return members


def gamepad_button(game_dir, edition="toe"):
    """Use the taller single-player scroll for the seven native menu rows."""
    original, _ = source_resource(game_dir, "UI/MainMenu2/SingleGame.(WindowMSButton).xdb", edition)
    button = ET.fromstring(original)
    button.attrib.pop("ObjectRecordID", None)
    button.find("Name").text = "PortGamepad"
    button.find("Placement/Position/First/y").text = "180"
    button.find("TextFileRef").set("href", "/UI/PortGamepad.txt")
    button.find("TooltipFileRef").set("href", "/UI/PortGamepadTooltip.txt")
    command = button.find("ButtonStates/Item/CommandsOnEnterState/Commands/Item")
    command.set("href", "/UI/PortGamepad.(UISDirectRunReaction).xdb#xpointer(/UISDirectRunReaction)")
    path = "UI/MainMenu2/PortGamepad.(WindowMSButton).xdb"
    members = {path: ET.tostring(button, encoding="utf-8", xml_declaration=True),
               "UI/PortGamepad.txt": utf16("Управление"),
               "UI/PortGamepadTooltip.txt": utf16("Сенсорные жесты, разделение армий, курсор и геймпад. Открыть справку."),
               "UI/PortGamepad.(UISDirectRunReaction).xdb": b'''<UISDirectRunReaction>
                 <ClassTypeID>554457792</ClassTypeID><SUIStateBaseFakeField>0</SUIStateBaseFakeField>
                 <ReactionForward href="/UI/PortGamepad.(ARSendGameMessage).xdb#xpointer(/ARSendGameMessage)"/>
                 <ReactionBackward/></UISDirectRunReaction>''',
               "UI/PortGamepad.(ARSendGameMessage).xdb": b'''<ARSendGameMessage>
                 <ClassTypeID>352859136</ClassTypeID><EventName>port_gamepad</EventName><IntParam>0</IntParam>
                 </ARSendGameMessage>'''}
    parent = "UI/MainMenu2/Menu.(WindowSimpleShared).xdb"
    original, _ = source_resource(game_dir, parent, edition)
    shared = ET.fromstring(original)
    children = shared.find("Children")
    quit_item = next(item for item in children if "Quit.(WindowMSButton).xdb" in item.get("href", ""))
    children.remove(quit_item)
    ET.SubElement(children, "Item", href="/" + path + "#xpointer(/WindowMSButton)")
    switch = ET.fromstring(ET.tostring(button))
    switch.find("Name").text = "PortSwitchGame"
    switch.find("Placement/Position/First/y").text = "216"
    switch.find("TextFileRef").set("href", "/UI/PortSwitchGame.txt")
    switch.find("TooltipFileRef").set("href", "/UI/PortSwitchGameTooltip.txt")
    switch.find("ButtonStates/Item/CommandsOnEnterState/Commands/Item").set(
        "href", "/UI/PortSwitchGame.(UISDirectRunReaction).xdb#xpointer(/UISDirectRunReaction)")
    switch_path = "UI/MainMenu2/PortSwitchGame.(WindowMSButton).xdb"
    members[switch_path] = ET.tostring(switch, encoding="utf-8", xml_declaration=True)
    members["UI/PortSwitchGame.txt"] = utf16("Переключить игру")
    members["UI/PortSwitchGameTooltip.txt"] = utf16("Выбрать установленную игру или открыть лаунчер.")
    members["UI/PortSwitchGame.(UISDirectRunReaction).xdb"] = members[
        "UI/PortGamepad.(UISDirectRunReaction).xdb"].replace(b"PortGamepad", b"PortSwitchGame")
    members["UI/PortSwitchGame.(ARSendGameMessage).xdb"] = members[
        "UI/PortGamepad.(ARSendGameMessage).xdb"].replace(b"port_gamepad", b"port_switch_game")
    ET.SubElement(children, "Item", href="/" + switch_path + "#xpointer(/WindowMSButton)")
    children.append(quit_item)
    if edition != "hof":
        shared.find("Background").set("href",
            "/UI/MainMenu2/SinglePlayer/SinglePlayerBack.(BackgroundSimpleTexture).xdb#xpointer(/BackgroundSimpleTexture)")
    else:
        shared.find("Background").set("href", "PortMenu.(BackgroundSimpleScallingTexture).xdb#xpointer(/BackgroundSimpleScallingTexture)")
        members["UI/MainMenu2/PortMenu.(BackgroundSimpleScallingTexture).xdb"] = b'''<BackgroundSimpleScallingTexture>
          <ClassTypeID>285694784</ClassTypeID><Texture href="/UI/MainMenu2/SelectCampaign/MenuPanel.(Texture).xdb#xpointer(/Texture)"/>
          <Color>-1</Color><Size><x>328</x><y>506</y></Size></BackgroundSimpleScallingTexture>'''
    members[parent] = ET.tostring(shared, encoding="utf-8", xml_declaration=True)
    menu_path = "UI/MainMenu2/Menu.(WindowSimple).xdb"
    original, _ = source_resource(game_dir, menu_path, edition)
    menu = ET.fromstring(original)
    menu.find("Placement/Size/First/y").text = "327"
    menu.find("Placement/Size/Second").text = "true"
    menu.find("Placement/Position/First/y").text = "-22" if edition == "toe" else "419"
    members[menu_path] = ET.tostring(menu, encoding="utf-8", xml_declaration=True)
    quit_path = "UI/MainMenu2/Quit.(WindowMSButton).xdb"
    original, _ = source_resource(game_dir, quit_path, edition)
    button = ET.fromstring(original)
    button.find("Placement/Position/First/y").text = "252"
    # The existing Android chooser queues the engine's original save-and-exit
    # path after selection; cancelling leaves the game running.
    button.find("ButtonStates/Item/CommandsOnEnterState/Commands/Item").set(
        "href", "/UI/PortSwitchGame.(UISDirectRunReaction).xdb#xpointer(/UISDirectRunReaction)")
    members[quit_path] = ET.tostring(button, encoding="utf-8", xml_declaration=True)
    return members


def inactive_chat_background(game_dir, edition="toe"):
    """Keep the chat activator clickable without painting its empty idle box."""
    name = "UI/MPChatInGame/ChatInputActivator.(WindowMSButtonShared).xdb"
    window = ET.fromstring(source_resource(game_dir, name, edition)[0])
    background = window.find("VisualStates/Item/Normal/Background")
    if background is None:
        raise ValueError("The native chat activator's idle background is missing")
    background.set("href", "")
    return {name: ET.tostring(window, encoding="utf-8", xml_declaration=True)}


def save_load_highlights(game_dir, edition="toe"):
    """Give the save-list buttons the same hover foreground as Game Options Accept."""
    members = {}
    for relative in ("Delete", "LoadSpecific/Load", "SaveSpecific/Save"):
        name = f"UI/SaveLoad/{relative}.(WindowMSButtonShared).xdb"
        window = ET.fromstring(source_resource(game_dir, name, edition)[0])
        for state in window.findall("VisualStates/Item"):
            normal = state.find("Normal/Background")
            hover = state.find("MouseOver/Background")
            foreground = state.find("MouseOver/Foreground")
            if normal is None or hover is None or state.find("Pushed/Background") is None:
                raise ValueError(edition + ": missing save/load button background: " + name)
            if foreground is None:
                raise ValueError(edition + ": incomplete save/load hover: " + name)
            if hover.get("href") == normal.get("href") and not foreground.get("href"):
                foreground.set("href", "/UI/Common/DlgButtons/Button_122_34_Highlight."
                                       "(BackgroundSimpleTexture).xdb#xpointer(/BackgroundSimpleTexture)")
        members[name] = ET.tostring(window, encoding="utf-8", xml_declaration=True)
    return members


def recruitment_input(game_dir, edition="toe"):
    """The numeric dial must not reject a digit because its rendered text reaches the right edge.

    CWindowEditLine's insert validates the full text width (minus a further 10 units), while
    SetText used by the dial bypasses that check. Auto-sized dials thus displayed 12/100 but
    accepted only 9/99 from a keyboard. Scrolling preserves the native numeric/availability
    checks and works with both IME and hardware keys, at every UI scale, in all three schemas.
    """
    name = "UI/Common/JogDial/5ButtEdit/Edit.(WindowEditLine).xdb"
    node = ET.fromstring(source_resource(game_dir, name, edition)[0])
    if node.findtext("Name") != "jd_editbox" or node.findtext("TextEntryType") != "ETET_NUMERIC":
        raise ValueError(edition + ": unrecognized native recruitment edit field")
    node.find("TextScroll").text = "true"
    node.find("MaxLength").text = "10"  # An army count is a signed 32-bit decimal, not unbounded text.
    return {name: ET.tostring(node, encoding="utf-8", xml_declaration=True)}


def cutscene_horplus(game_dir, edition="toe"):
    """Expose the existing wide 3D viewport without scaling actors or fonts."""
    members = {}

    def resource(name):
        return ET.fromstring(source_resource(game_dir, name, edition)[0])

    def put(name, window):
        members[name] = ET.tostring(window, encoding="utf-8", xml_declaration=True)

    def horizontal(window, low=0, high=0):
        placement = window.find("Placement")
        placement.find("HorAllign/First").text = "EPA_MARGIN"
        placement.find("HorAllign/Second").text = "true"
        for name, value in (("LowerMargin", low), ("UpperMargin", high)):
            placement.find(name + "/First/x").text = str(value)
            placement.find(name + "/Second").text = "true"

    def bottom(window, gap):
        placement = window.find("Placement")
        placement.find("VerAllign/First").text = "EPA_HIGH_END"
        placement.find("VerAllign/Second").text = "true"
        placement.find("Position/First/y").text = str(-gap)
        placement.find("Position/Second").text = "true"

    for screen, shared in (("DialogueScreen", "DialogueScreen"),
                           ("CutsceneScreen", "CusceneScreen")):
        name = f"UI/{screen}.(WindowScreen).xdb"
        window = resource(name)
        # 1.6/2.1 use Placement; the separate screen-alignment fields arrived in 3.1.
        for axis in ("HorAlign", "VerAlign"):
            alignment = window.find(axis)
            if alignment is not None:
                alignment.text = "ALIGN_SCREEN"
        horizontal(window)
        window.find("Placement/VerAllign/First").text = "EPA_MARGIN"
        window.find("Placement/VerAllign/Second").text = "true"
        put(name, window)
        name = f"UI/{shared}.(WindowScreenShared).xdb"
        window = resource(name)
        horizontal(window)
        window.find("Placement/VerAllign/First").text = "EPA_MARGIN"
        window.find("Placement/VerAllign/Second").text = "true"
        children = window.find("Children")
        for child in list(children):
            if child.get("href", "").startswith("Common/BlackBorder/"):
                children.remove(child)
        put(name, window)

    for panel, height in (("DialogueTop", 64), ("DialoguePanel", 256)):
        name = f"UI/DialogueScreen/{panel}.(WindowSimple).xdb"
        window = resource(name)
        horizontal(window)
        if panel == "DialoguePanel":
            bottom(window, 0)
            # Only rows 110..255 of the 256-high DDS are fully opaque. Stretch
            # the paper along with its window to leave room for both fixed rows.
            window.find("Name").text = "PortDialoguePanel"
            window.find("Placement/Size/First/y").text = "352"
            window.find("Placement/Size/Second").text = "true"
        put(name, window)
        name = f"UI/DialogueScreen/{panel}.(WindowSimpleShared).xdb"
        window = resource(name)
        background_name = f"Port{panel}.(BackgroundSimpleScallingTexture).xdb"
        window.find("Background").set("href", background_name + "#xpointer(/BackgroundSimpleScallingTexture)")
        put(name, window)
        members[f"UI/DialogueScreen/{background_name}"] = (
            '<BackgroundSimpleScallingTexture><ClassTypeID>285694784</ClassTypeID>'
            f'<Texture href="{panel}.(Texture).xdb#xpointer(/Texture)"/>'
            f'<Color>-1</Color><Size><x>1024</x><y>{height}</y></Size>'
            '</BackgroundSimpleScallingTexture>').encode()

    name = "UI/DialogueScreen/SkipScene.(WindowMSButton).xdb"
    window = resource(name)
    window.find("Placement/HorAllign/First").text = "EPA_HIGH_END"
    window.find("Placement/HorAllign/Second").text = "true"
    window.find("Placement/Position/First/x").text = "-36"
    bottom(window, 16)
    put(name, window)
    # On a 768-high canvas the solid paper starts at ceil(416 + 352*110/256)
    # = 568. The name occupies [574, 622), the dialogue [626, 752).
    for label, row_height, bottom_gap in (("HeroName", 48, 146), ("HeroText", 126, 16)):
        name = f"UI/DialogueScreen/{label}.(WindowTextView).xdb"
        window = resource(name)
        horizontal(window, 51, 188)
        bottom(window, bottom_gap)
        window.find("Placement/Size/First/y").text = str(row_height)
        window.find("Placement/Size/Second").text = "true"
        # Native SetText otherwise collapses the high-end-anchored row to the
        # stock font height before the draw pass builds the larger glyphs.
        window.find("ResizeOnTextSet").text = "false"
        put(name, window)
    name = "UI/DialogueScreen/HeroFace.(WindowSimple).xdb"
    window = resource(name)
    bottom(window, 14)
    put(name, window)
    name = "UI/CutsceneScreen/SubtitlesArea.(WindowStaticText).xdb"
    window = resource(name)
    horizontal(window)
    put(name, window)
    return members


def legacy_widescreen(game_dir, reference_dir, edition, members):
    """Use the later game's anchor policy with each old screen's own geometry.

    At 1024x768 every rebased control keeps its old position and size. Wider
    parents move edge groups and centres; their icons, fonts and native actions
    remain original. Only children of a full-span screen/container are rebased.
    """
    if edition == "toe":
        return {}
    import posixpath
    modes = {"EPA_LOW_END": 0, "ERA_CENTER": 1, "EPA_HIGH_END": 2, "EPA_MARGIN": 3}
    aligns = {"ALIGN_LOW_END": 0, "ALIGN_CENTER": 1, "ALIGN_HIGH_END": 2, "ALIGN_SCREEN": 3}
    changed = {}
    with ExitStack() as stack:
        def index(folder, version):
            result = {}
            for pak in reversed(resource_archives(version)):
                path = Path(folder) / pak
                if not path.is_file():
                    continue
                archive = stack.enter_context(zipfile.ZipFile(path))
                for name in archive.namelist():
                    if name.lower().startswith("ui/") and name.lower().endswith(".xdb"):
                        result[name.lower()] = (name, archive)
            return result
        originals, reference = index(game_dir, edition), index(reference_dir, "toe")
        critical = ("AdventureScreen-Heavy", "TownScreen", "HeroScreen3", "CombatScreen-Heavy",
                    "MainMenu2", "GameOptions", "SetFirstProfileName/SetFirstProfileName")
        for screen in critical:
            name = ("UI/" + screen + ".(WindowScreen).xdb").lower()
            if name not in originals or name not in reference:
                raise ValueError(edition + ": required widescreen reference resource is missing: " + name)
        cache = {}
        overlay = {name.lower(): name for name in members}

        def load(name, guide=False):
            key = (guide, name.lower())
            if key not in cache:
                actual, archive = (reference if guide else originals)[name.lower()]
                data = members[overlay[name.lower()]] if not guide and name.lower() in overlay else archive.read(actual)
                cache[key] = ET.fromstring(data)
            return cache[key]

        def linked(name, href):
            path = href.split("#", 1)[0]
            return path.lstrip("/") if path.startswith("/") else posixpath.normpath(posixpath.dirname(name) + "/" + path)

        def field(name, label, guide=False, seen=()):
            if name.lower() in seen:
                raise ValueError("Cyclic UI Shared resource: " + name)
            node = load(name, guide)
            own = node.find("Placement/" + label)
            shared = node.find("Shared")
            if own is not None and (own.findtext("Second") == "true" or shared is None or not shared.get("href")):
                return own.find("First")
            if shared is not None and shared.get("href"):
                return field(linked(name, shared.get("href")), label, guide, (*seen, name.lower()))
            return own.find("First") if own is not None else None

        def value(name, label):
            node = field(name, label)
            return [float(node.findtext(axis)) for axis in ("x", "y")]

        def put(name):
            actual = originals[name.lower()][0]
            changed[overlay.get(name.lower(), actual)] = ET.tostring(load(name), encoding="utf-8", xml_declaration=True)

        def set_mode(name, axis, mode):
            label = ("HorAllign", "VerAllign")[axis]
            node = load(name).find("Placement/" + label)
            node.find("First").text = tuple(modes)[mode]
            node.find("Second").text = "true"

        def set_vector(name, label, values):
            node = load(name).find("Placement/" + label)
            for axis, number in zip(("x", "y"), values):
                node.find("First/" + axis).text = format(number, ".9g")
            node.find("Second").text = "true"

        def children(name):
            node = load(name)
            shared = node.find("Shared")
            result = children(linked(name, shared.get("href"))) if shared is not None and shared.get("href") else []
            return list(dict.fromkeys(result + [linked(name, child.get("href")) for child in node.findall("Children/Item")]))

        def migrate(name, span, seen, policies=None):
            if name.lower() in seen or name.lower() not in originals or name.lower() not in reference:
                return
            seen.add(name.lower())
            node = load(name)
            if node.find("Placement") is None:
                return
            before = ET.tostring(node)
            position, size = value(name, "Position"), value(name, "Size")
            lower, upper = value(name, "LowerMargin"), value(name, "UpperMargin")
            full = []
            for axis, label in enumerate(("HorAllign", "VerAllign")):
                old = modes[field(name, label).text]
                new = policies[axis] if policies is not None else modes[field(name, label, True).text]
                extent = span[axis] - lower[axis] - upper[axis] if old == 3 else size[axis]
                origin = (lower[axis] if old == 3 else position[axis] +
                          math.trunc((span[axis] - math.trunc(extent)) * .5) if old == 1 else
                          position[axis] + span[axis] - extent if old == 2 else position[axis])
                if old != new:
                    set_mode(name, axis, new)
                    if new == 3:
                        lower[axis], upper[axis] = origin, span[axis] - origin - extent
                    else:
                        position[axis] = origin - (math.trunc((span[axis] - math.trunc(extent)) * .5) if new == 1 else
                                                  span[axis] - extent if new == 2 else 0)
                        size[axis] = extent
                full.append(new == 3 and abs(origin) < 1 and abs(extent - span[axis]) < 1)
            if ET.tostring(node) != before:
                set_vector(name, "Position", position)
                set_vector(name, "Size", size)
                set_vector(name, "LowerMargin", lower)
                set_vector(name, "UpperMargin", upper)
                put(name)
            if all(full):
                for child in children(name):
                    migrate(child, span, seen)

        def own_picture(name):
            """The full-size picture of a screen as a centred window under the screen's other windows.

            1.6/2.1 draw the LAN "Create game" parchment as the background of the screen itself: a root
            that spans a wide display left it at the left edge while its centred content moved away. ToE
            gave the picture a window of its own; this is that window, made from the edition's own files."""
            node = load(name)
            shared = linked(name, node.find("Shared").get("href")) if node.find("Shared") is not None else ""
            if shared.lower() not in originals or shared.lower() not in reference:
                return
            picture, guide = load(shared).find("Background"), load(shared, True)
            if picture is None or not picture.get("href") or guide.find("Background").get("href"):
                return
            for item in guide.findall("Children/Item"):
                window = linked(shared, item.get("href"))
                if window.lower() in originals or window.lower() not in reference:
                    continue
                drawn = linked(window, load(window, True).find("Shared").get("href"))
                source = load(drawn, True).find("Background")
                if source is None or not source.get("href") or \
                        linked(drawn, source.get("href")).lower() != linked(shared, picture.get("href")).lower():
                    continue
                base = "UI/SaveLoad/Background.(WindowSimple%s).xdb"
                frame, content = (ET.fromstring(originals[(base % part).lower()][1].read(originals[(base % part).lower()][0]))
                                  for part in ("", "Shared"))
                for part in (frame, content):
                    part.attrib.pop("ObjectRecordID", None)
                frame.find("Shared").set("href", "/" + drawn + "#xpointer(/WindowSimpleShared)")
                for label in ("HorAllign", "VerAllign"):
                    frame.find("Placement/" + label + "/First").text = "ERA_CENTER"
                    frame.find("Placement/" + label + "/Second").text = "true"
                for axis, extent in (("x", "1024"), ("y", "768")):
                    frame.find("Placement/Size/First/" + axis).text = extent
                frame.find("Placement/Size/Second").text = "true"
                content.find("Background").set("href", "/" + linked(shared, picture.get("href")) + "#" + picture.get("href").split("#", 1)[1])
                for target, part in ((window, frame), (drawn, content)):
                    changed[target] = ET.tostring(part, encoding="utf-8", xml_declaration=True)
                ET.SubElement(load(shared).find("Children"), "Item", href="/" + window + "#xpointer(/WindowSimple)")
                picture.attrib.clear()
                put(shared)
                return
            raise ValueError(edition + ": the background of a full-span screen has no window in ToE: " + name)

        for key, (name, _) in originals.items():
            if not key.endswith(".(windowscreen).xdb") or key not in reference:
                continue
            # These have their own reviewed art/caption/skip placement above.
            if key in ("ui/pwlscreen.(windowscreen).xdb", "ui/dialoguescreen.(windowscreen).xdb", "ui/cutscenescreen.(windowscreen).xdb"):
                continue
            guide = load(name, True)
            policies = [guide.findtext(label) for label in ("HorAlign", "VerAlign")]
            if any(policy not in aligns for policy in policies):
                if any(key == ("UI/" + screen + ".(WindowScreen).xdb").lower() for screen in critical):
                    raise ValueError(edition + ": unrecognized ToE widescreen screen policy: " + name)
                continue
            migrate(name, (1024, 768), set(), [aligns[policy] for policy in policies])
            if policies == ["ALIGN_SCREEN", "ALIGN_SCREEN"]:
                own_picture(name)
        # Its ToE resource also retains the old left anchor; native town-name text uses this window.
        migrate("UI/TownScreen/BuildingDesc.(WindowStaticText).xdb", (1024, 768), set(), [1, 0])
        # UIGameRoot creates this five-button hero dial separately from the screen's children.
        migrate("UI/Common/JogDial/JogDial.xdb", (1024, 768), set())
        # The same goes for the fade messages (new day and week, tactics: FadeParams) and UIGameRoot's
        # announcement boxes, turn timer, edit dial, Fort on the Hill, objectives and enemy hero panel:
        # their parent is the full-span screen root, so 1.6/2.1 kept them at 1024x768 positions.
        fades = [name for key, (name, _) in sorted(originals.items())
                 if key.startswith("ui/adventurescreen/fademessage/") and key.endswith(".(windowsimple).xdb")]
        for name in fades + ["UI/Announcement/Announcement_WindowSimple.xdb",
                             "UI/Announcement/Announcement_Wide.(WindowSimple).xdb",
                             "UI/AdventureScreen/TurnTimeNotify/Timer.(WindowSimple).xdb",
                             "UI/Common/JogDial/EditJogDial.(WindowSimple).xdb",
                             "UI/FortHill/FortHill.(WindowSimple).xdb",
                             "UI/MissionObjectives/Main.(WindowSimple).xdb",
                             "UI/CombatArena-Heavy/TripleRotatorRight.(WindowSimple).xdb"]:
            migrate(name, (1024, 768), set())
    return changed


def scenario_selection(game_dir, edition="toe"):
    """Native selection frame for the swipeable scenario options."""
    base = "UI/HavenTraining/ArmyHolder/Creature/Selection"
    icon_path = "UI/MPWait/PlayersList/Item/Icon.(WindowTextViewShared).xdb"
    window = ET.fromstring(source_resource(game_dir, base + ".(WindowSimple).xdb", edition)[0])
    shared = ET.fromstring(source_resource(game_dir, base + ".(WindowSimpleShared).xdb", edition)[0])
    icon = ET.fromstring(source_resource(game_dir, icon_path, edition)[0])
    for node in (window, shared):
        node.attrib.pop("ObjectRecordID", None)
    window.find("Name").text = "PortChoiceSelection"
    window.find("Visible").text = "false"
    window.find("Priority").text = "100"
    window.find("Shared").set("href", "/UI/PortChoiceSelection.(WindowSimpleShared).xdb#xpointer(/WindowSimpleShared)")
    for axis in ("x", "y"):
        window.find("Placement/Position/First/" + axis).text = "0"
    shared.find("Flags/Transparent").text = "true"
    shared.find("Background").set("href", "/" + base + ".(BackgroundSimpleTexture).xdb#xpointer(/BackgroundSimpleTexture)")
    ET.SubElement(icon.find("Children"), "Item", href="/UI/PortChoiceSelection.(WindowSimple).xdb#xpointer(/WindowSimple)")
    return {name: ET.tostring(node, encoding="utf-8", xml_declaration=True) for name, node in (
        (icon_path, icon), ("UI/PortChoiceSelection.(WindowSimple).xdb", window),
        ("UI/PortChoiceSelection.(WindowSimpleShared).xdb", shared))}


def income_frame_dds():
    """32px straight-alpha BGRA frame; 8x8 coverage samples smooth both radii."""
    def inside(x, y, inset, radius):
        cx = min(max(x, inset + radius), 32 - inset - radius)
        cy = min(max(y, inset + radius), 32 - inset - radius)
        return (x - cx) ** 2 + (y - cy) ** 2 <= radius ** 2

    pixels = bytearray()
    for y in range(32):
        for x in range(32):
            outer = inner = 0
            for sy in range(8):
                for sx in range(8):
                    px, py = x + (sx + .5) / 8, y + (sy + .5) / 8
                    outer += inside(px, py, 0, 6)
                    inner += inside(px, py, 2, 4)
            alpha = (outer - inner) * 255 + inner * 242
            for border, fill in ((0x71, 0x15), (0xB7, 0x1C), (0xD8, 0x22)):
                pixels.append(round(((outer - inner) * 255 * border + inner * 242 * fill) / alpha) if alpha else 0)
            pixels.append(round(alpha / 64))
    header = [124, 0x100F, 32, 32, 128, 0, 1] + [0] * 11
    header += [32, 0x41, 0, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000]
    header += [0x1000, 0, 0, 0, 0]
    return b"DDS " + struct.pack("<31I", *header) + pixels


def copied_window_date(date_time):
    """One DOS timestamp tick newer than the original, including date rollover."""
    return (datetime(*date_time) + timedelta(seconds=2)).timetuple()[:6]


def income_mod_owned_window(name):
    # Hero mods replace this complete descriptor in all three editions.
    return name.replace("\\", "/").lstrip("/").casefold() == "ui/heroscreen3.(windowscreenshared).xdb"


def daily_income(game_dir, edition="toe", members=None, entry_dates=None):
    """Predeclare a root sibling for resource-bar consumers except mod-owned heroes.

    Host SetPlacement follows the live cells; these coordinates are only defaults.
    Compose with previous overrides so this cannot discard widescreen/launcher edits.
    """
    members = members or {}
    out = {}

    def load(name):
        node = ET.fromstring(members.get(name) or source_resource(game_dir, name, edition)[0])
        node.attrib.pop("ObjectRecordID", None)
        return node

    def put(name, node):
        out[name] = ET.tostring(node, encoding="utf-8", xml_declaration=True)

    def geometry(node, x, y, width, height):
        for field, values in (("Position", (x, y)), ("Size", (width, height))):
            for axis, value in zip(("x", "y"), values):
                node.find(f"Placement/{field}/First/{axis}").text = str(value)
            node.find(f"Placement/{field}/Second").text = "true"
        for axis in ("HorAllign", "VerAllign"):
            node.find(f"Placement/{axis}/First").text = "EPA_LOW_END"
            node.find(f"Placement/{axis}/Second").text = "true"

    base = "UI/HavenTraining/ArmyHolder/Creature/Selection"
    window = load(base + ".(WindowSimple).xdb")
    shared = load(base + ".(WindowSimpleShared).xdb")
    window.find("Name").text = "PortDailyIncome"
    window.find("Visible").text = "false"
    window.find("Priority").text = "100"
    window.find("Shared").set("href", "/UI/PortDailyIncome.(WindowSimpleShared).xdb#xpointer(/WindowSimpleShared)")
    geometry(window, 0, 36, 697, 24)
    shared.find("Background").set("href", "/UI/PortIncomeFrame.(BackgroundTiledTexture).xdb#xpointer(/BackgroundTiledTexture)")
    shared.find("Flags/Transparent").text = "true"
    children = shared.find("Children")
    children.clear()
    for index, (name, x, width) in enumerate((("Label", 0, 162),
            ("Wood", 82, 57), ("Ore", 164, 57), ("Mercury", 246, 57),
            ("Crystal", 328, 57), ("Sulfur", 410, 57), ("Gem", 492, 57), ("Gold", 574, 84))):
        path = f"UI/PortDailyIncome/{name}.(WindowStaticText).xdb"
        text = load("UI/ResourceBar/resource-bar_(2)/wood-text.(WindowStaticText).xdb")
        text.find("Name").text = name
        text.find("TooltipFileRef").set("href", "")
        text.find("Shared").set("href", "/UI/PortDailyIncomeText.(WindowStaticTextShared).xdb#xpointer(/WindowStaticTextShared)")
        text.find("TextString").set("href", "/UI/PortDailyIncome.(ForegroundTextString).xdb#xpointer(/ForegroundTextString)")
        if index == 0:
            text.find("TextString").set("href", "/UI/PortDailyIncomeLabel.(ForegroundTextString).xdb#xpointer(/ForegroundTextString)")
        geometry(text, x, 2, width, 20)
        put(path, text)
        ET.SubElement(children, "Item", href="/" + path + "#xpointer(/WindowStaticText)")
    style = load("UI/ResourceBar/res-other.(WindowStaticTextShared).xdb")
    style.find("Flags/Transparent").text = "true"
    style.find("Background").attrib.clear()
    put("UI/PortDailyIncomeText.(WindowStaticTextShared).xdb", style)
    foreground = load("UI/ResourceBar/Resource.(ForegroundTextString).xdb")
    foreground.find("Shared").set("href", "/UI/PortDailyIncome.(ForegroundTextStringShared).xdb#xpointer(/ForegroundTextStringShared)")
    foreground.find("TextStringFileRef").set("href", "/UI/PortResourceIncomePerDay.txt")
    format_shared = load("UI/ResourceBar/Resource.(ForegroundTextStringShared).xdb")
    format_shared.find("FormatStringFileRef").set("href", "/UI/PortResourceIncomeFormat.txt")
    put("UI/PortDailyIncome.(ForegroundTextString).xdb", foreground)
    put("UI/PortDailyIncome.(ForegroundTextStringShared).xdb", format_shared)
    # All eight texts use a named wide-string value. The label is supplied in the
    # launcher's selected language by GameActivity.resourceIncomeLabel (EN/RU/DE/PL).
    out["UI/PortResourceIncomePerDay.txt"] = utf16("<value=count>")
    out["UI/PortResourceIncomeFormat.txt"] = utf16("<resource_bar><left>")
    foreground.find("Shared").set("href", "/UI/PortDailyIncomeLabel.(ForegroundTextStringShared).xdb#xpointer(/ForegroundTextStringShared)")
    format_shared.find("FormatStringFileRef").set("href", "/UI/PortResourceIncomeLabelFormat.txt")
    put("UI/PortDailyIncomeLabel.(ForegroundTextString).xdb", foreground)
    put("UI/PortDailyIncomeLabel.(ForegroundTextStringShared).xdb", format_shared)
    out["UI/PortResourceIncomeLabelFormat.txt"] = utf16("<resource_bar><right>")
    frame = load("UI/Tooltips/CommonAdvObjTooltip/Background.(BackgroundTiledTexture).xdb")
    frame.find("Texture").set("href", "/UI/PortIncomeFrame.(Texture).xdb#xpointer(/Texture)")
    # Maps are pixel bounds in the atlas, Size is the corresponding UI tile size.
    for name, rect in {"rLT": (0, 0, 10, 10), "rRT": (22, 0, 32, 10),
                       "rLB": (0, 22, 10, 32), "rRB": (22, 22, 32, 32),
                       "rT": (10, 0, 22, 10), "rL": (0, 10, 10, 22),
                       "rR": (22, 10, 32, 22), "rB": (10, 22, 22, 32),
                       "rF": (10, 10, 22, 22)}.items():
        for axis, value in zip(("x1", "y1", "x2", "y2"), rect):
            frame.find(f"{name}/Maps/{axis}").text = str(value)
        for axis, value in zip(("x", "y"), (rect[2] - rect[0], rect[3] - rect[1])):
            frame.find(f"{name}/Size/{axis}").text = str(value)
    put("UI/PortIncomeFrame.(BackgroundTiledTexture).xdb", frame)
    texture = load("Textures/Interface/Tooltips/Hero/Background.xdb")
    texture.find("DestName").set("href", "PortIncomeFrame.(Texture).dds")
    for field, value in (("Width", "32"), ("Height", "32"), ("Format", "TF_8888")):
        texture.find(field).text = value
    put("UI/PortIncomeFrame.(Texture).xdb", texture)
    out["UI/PortIncomeFrame.(Texture).dds"] = income_frame_dds()
    put("UI/PortDailyIncome.(WindowSimple).xdb", window)
    put("UI/PortDailyIncome.(WindowSimpleShared).xdb", shared)
    seen = set()
    source_dates = {}
    for archive_name in resource_archives(edition):
        archive_path = Path(game_dir) / archive_name
        if not archive_path.exists():
            continue
        with zipfile.ZipFile(archive_path) as archive:
            for name in archive.namelist():
                if name.casefold() in seen:
                    continue
                seen.add(name.casefold())
                if income_mod_owned_window(name):
                    continue
                if not name.endswith(".xdb") or "Window" not in name:
                    continue
                source_dates[name] = archive.getinfo(name).date_time
                data = members.get(name) or archive.read(name)
                if not re.search(rb"resource-bar(?:-heavy)?\.\(WindowSimple\)", data):
                    continue
                node = ET.fromstring(data)
                children = node.find("Children")
                if children is None:
                    continue
                ET.SubElement(children, "Item", href="/UI/PortDailyIncome.(WindowSimple).xdb#xpointer(/WindowSimple)")
                put(name, node)
                if entry_dates is not None:
                    entry_dates[name] = copied_window_date(source_dates[name])
    # The ToE adventure HUD (AdventureScreen-Heavy) instantiates only its original root
    # children on device (gen12e diagnostic), but it does build the bar's own children:
    # also nest the row in the heavy bar; the host finds it by a bounded tree search.
    heavy = "UI/ResourceBar/resource-bar-heavy.(WindowSimpleShared).xdb"
    try:
        # Keep ObjectRecordID: this replaces an existing record, unlike the copied templates.
        node = ET.fromstring(members.get(heavy) or source_resource(game_dir, heavy, edition)[0])
    except (KeyError, FileNotFoundError, TypeError, ET.ParseError):
        node = None
    children = node.find("Children") if node is not None else None
    if children is not None:
        ET.SubElement(children, "Item", href="/UI/PortDailyIncome.(WindowSimple).xdb#xpointer(/WindowSimple)")
        put(heavy, node)
        if entry_dates is not None and heavy in source_dates:
            entry_dates[heavy] = copied_window_date(source_dates[heavy])
    return out


def build_port_ui_override(root=ROOT, game_dir=None, edition="toe"):
    root = Path(root)
    if game_dir is None:
        from editions import game_directory
        game_dir = game_directory(edition, root)
    game_dir = root / game_dir
    original, source = source_resource(game_dir, UICONSTS, edition)
    patched = patch_uiconsts(original, edition)
    members = {UICONSTS: patched, **texts(edition), **loading_logo(game_dir, edition), **launcher_buttons(game_dir, edition),
               **gamepad_button(game_dir, edition), **combo_rows(game_dir, edition)}
    if edition != "toe":
        from editions import game_directory
        members.update(legacy_widescreen(game_dir, game_directory("toe", root), edition, members))
    # Apply custom scene geometry after the shared ToE anchor migration.
    members.update(cutscene_horplus(game_dir, edition))
    members.update(inactive_chat_background(game_dir, edition))
    members.update(scenario_selection(game_dir, edition))
    members.update(recruitment_input(game_dir, edition))
    members.update(save_load_highlights(game_dir, edition))
    entry_dates = {}
    members.update(daily_income(game_dir, edition, members, entry_dates))
    # Earlier transforms (including legacy widescreen migration) must not shadow
    # an edition-compatible hero mod either. The host can use its Android fallback.
    members = {name: data for name, data in members.items() if not income_mod_owned_window(name)}
    output = root / ("build/data-overrides" + ("-" + edition if edition != "toe" else "")) / PAK_NAME
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix(".pak.tmp")
    with zipfile.ZipFile(temporary, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name in sorted(members):
            info = zipfile.ZipInfo(name, entry_dates.get(name, ZIP_DATE))
            info.create_system = 0
            info.external_attr = 0x20
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, members[name], compresslevel=9)
    temporary.replace(output)
    receipt = {
        "edition": edition,
        "pak": PAK_NAME, "sha256": hashlib.sha256(output.read_bytes()).hexdigest(),
        "size": output.stat().st_size, "source": source,
        "source_sha256": hashlib.sha256(original).hexdigest(),
        "options": [option[0] for option in options(edition)],
    }
    (output.parent / (PAK_NAME[:-4] + ".json")).write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    return output, receipt


if __name__ == "__main__":
    path, receipt = build_port_ui_override()
    print(path)
    print(json.dumps(receipt, indent=2, ensure_ascii=False))
