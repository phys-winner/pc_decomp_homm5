"""Короткий диагноз по логу игрока: python -X utf8 tools/log_report.py LOG_OR_ZIP_OR_FOLDER...

Reads homm5.log (any edition, current or rotated), a report ZIP of the launcher's "Send report" or a userdata
folder, and prints in Russian what the game was doing, how fast it ran, what limited it and what to try.
Lines of android/host/session_log.c: [session] [scene] [perf] [hitch] [total]; the totals are rebuilt from the
[perf] lines, so a log cut off by a kill reads the same. Older logs: [h5r] frame / submit and the old [hitch]."""
import argparse
import re
import sys
import zipfile
from collections import Counter, defaultdict
from pathlib import Path

SCENES = {"start": "запуск", "menu": "меню", "loading": "загрузка", "map": "карта", "ai": "ход ИИ", "town": "город",
          "battle": "бой", "cutscene": "ролик", "game": "вся игра", "all": "всего"}
BOUNDS = {"limiter": "ограничитель FPS", "gpu": "видеоядро (GPU)", "cpu-game": "процессор: поток игры",
          "cpu-render": "процессор: поток рендерера", "cpu-starved": "процессору не дают времени", "mixed": "смешанно"}
CAUSES = {"shader": "сборка шейдеров", "file": "чтение файлов", "texture": "загрузка текстур", "save": "сохранение",
          "ai": "расчёт хода ИИ", "lost-cpu": "система отняла процессор", "lock": "ожидание другого потока игры",
          "gpu": "ожидание GPU", "low-memory": "нехватка памяти (подкачка)", "game-cpu": "работа самой игры", "unknown": "не определена",
          "compile": "сборка шейдеров", "link": "сборка шейдеров", "cached-program": "сборка шейдеров", "open": "чтение файлов",
          "map": "чтение файлов", "find": "чтение файлов", "read": "чтение файлов"}
PAIR = re.compile(r'([\w.]+)=("[^"]*"|\S+)')


def pairs(line):
    return {key: value.strip('"') for key, value in PAIR.findall(line)}


def number(text, default=None):
    match = re.match(r"-?\d+(?:\.\d+)?", text or "")
    return float(match.group()) if match else default


class Log:
    def __init__(self, name, text):
        self.name, self.perf, self.hitches, self.scenes, self.changes = name, [], [], [], []
        self.header = self.exit = self.renderer = None
        self.passport, self.changed, self.switches, self.mods, self.errors = {}, {}, "", "", []
        self.old, self.verbose, self.crash, self.stalls = [], False, None, 0
        for line in text.splitlines():
            self.read(line.rstrip())

    def read(self, line):
        if line.startswith("[perf] t="):
            self.perf.append(pairs(line))
        elif line.startswith("[hitch] "):
            values = pairs(line)
            if "no frame for" in line:
                self.stalls += values.get("scene") not in ("loading", "start")
            elif "cause" in values:
                self.hitches.append((number(values.get("ms"), 0), values.get("scene", "game"), values["cause"]))
            else:
                old = re.match(r"\[hitch\] frame \d+: ([\d.]+) ms;(.*)", line)
                if old:
                    work = [(float(ms), kind) for kind, ms in re.findall(r" ([\w-]+) \d+/([\d.]+) ms", old[2])]
                    wall = float(old[1])
                    most = max(work, default=(0, ""))
                    self.hitches.append((wall, "game", most[1] if most[0] >= wall * .3 else "unknown"))
        elif line.startswith("[scene] "):
            self.scenes.append(pairs(line))
        elif line.startswith("[session] "):
            self.session(line)
        elif line.startswith("[exit] "):
            self.exit = line[7:]
        elif line.startswith("[h5r] frame "):
            match = re.match(r"\[h5r\] frame (\d+) \((.*?)\): ([\d.]+) fps; per frame ([\d.]+) ms wall, ([\d.]+) ms cpu, "
                             r"([\d.]+) ms machine wait, ([\d.]+) ms present, (\d+) draws", line)
            if match:
                self.old.append({"frame": int(match[1]), "fps": float(match[3]), "wall": float(match[4]), "cpu": float(match[5]),
                                 "lock": float(match[6]), "present": float(match[7]), "draws": int(match[8]), "worker": 0.0,
                                 "gpu": number((re.search(r"([\d.]+) ms GPU", line) or [0, "0"])[1], 0)})
                self.renderer = self.renderer or match[2]
        elif line.startswith("[gl] frame "):
            match = re.match(r"\[gl\] frame (\d+): ([\d.]+) fps; per frame ([\d.]+) ms wall, ([\d.]+) ms cpu, ([\d.]+) ms machine wait, "
                             r"(\d+) draws(?:, ([\d.]+) ms swap)?", line)
            if match:
                self.old.append({"frame": int(match[1]), "fps": float(match[2]), "wall": float(match[3]), "cpu": float(match[4]),
                                 "lock": float(match[5]), "present": float(match[7] or 0), "draws": int(match[6]), "worker": 0.0, "gpu": 0.0})
                self.renderer = "OpenGL ES (старый слой)"
        elif line.startswith("[h5r] submit ") and self.old:
            worker = re.search(r"([\d.]+) ms worker", line)
            if worker:
                self.old[-1]["worker"] = float(worker[1])
        elif re.search(r"^\[void\] (?:host signal|FATAL)|^\[java\] uncaught exception", line):
            self.crash = self.crash or line[:200]
        elif "VirtualAlloc" in line or line.startswith("[h5r] attachment-"):
            self.verbose = True

    def session(self, line):
        values = pairs(line)
        if re.match(r"\[session\] Heroes V ", line):
            self.header = line[10:]
        elif "passport" in line:
            self.passport.update(values)
        elif " switches " in line[:22]:
            self.switches = f"{values.get('app', '')} / {values.get('edition', '')}"
            self.verbose |= "verbose" in re.split(r"[,:]", values.get("app", ""))
        elif " files " in line[:20]:
            self.mods = values.get("mods", "")
        elif re.match(r"\[session\] t=\S+ edition=", line):
            self.passport.update({key: value for key, value in values.items() if key != "t"})
            renderer = re.search(r"renderer=(.*?) driver=", line)
            self.renderer = renderer[1] if renderer else self.renderer
        elif re.match(r"\[session\] t=\S+ changed", line):
            for name, value, standard in re.findall(r"(\S+?)=(\S*?)\(default:([^)]*)\)", line):
                self.changed[name] = (value, standard)
        elif " setting " in line[:32]:
            self.changes.append(line.split(" setting ", 1)[1])
        elif "[exit]" in line and not self.exit:
            self.exit = line.split("[exit] ", 1)[1]


def scene_table(log):
    """scene -> seconds, frames, worst p99, hitches, seconds by bound."""
    table = defaultdict(lambda: {"s": 0.0, "frames": 0.0, "p99": [], "hitches": 0, "worst": 0.0, "bound": Counter(), "share": Counter()})
    for row in log.perf:
        scene, seconds = table[row.get("scene", "game")], number(row.get("s"), 0)
        scene["s"] += seconds
        scene["frames"] += seconds * number(row.get("fps"), 0)
        scene["p99"].append((seconds, number(row.get("p99"), 0)))
        scene["hitches"] += int(number(row.get("hitches"), 0))
        scene["worst"] = max(scene["worst"], number(row.get("worst"), 0))
        scene["bound"][row.get("bound", "mixed")] += seconds
        for part in ("game", "lock", "present", "render"):
            scene["share"][part] += seconds * number(row.get(part), 0)
    if not log.perf and log.old:
        before = 0
        for row in log.old:
            frames, before = max(row["frame"] - before, 0), row["frame"]
            seconds = frames * row["wall"] / 1000
            busy, worker = (row["cpu"] + row["lock"]) / max(row["wall"], .01), row["worker"] / max(row["wall"], .01)
            gpu = row["gpu"] / max(row["wall"], .01)
            bound = "gpu" if gpu >= .85 else "cpu-game" if busy >= .85 else "cpu-render" if worker >= .85 else \
                "gpu" if busy <= .6 and row["present"] >= row["wall"] * .25 else "limiter" if busy <= .6 and row["fps"] >= 28 else "mixed"
            scene = table["game"]
            scene["s"] += seconds
            scene["frames"] += frames
            scene["bound"][bound] += seconds
        table["game"]["hitches"] = len(log.hitches)
        table["game"]["worst"] = max((ms for ms, _, _ in log.hitches), default=0)
    return table


def tail99(rows):
    """The 99th percentile that nine tenths of the time stayed below."""
    total, seen = sum(s for s, _ in rows), 0.0
    for seconds, value in sorted(rows, key=lambda row: row[1]):
        seen += seconds
        if seen >= total * .9:
            return value
    return 0.0


def device_lines(log):
    lines, facts = [], {}
    heat = [number(r.get("battery_c")) for r in log.perf if number(r.get("battery_c")) is not None]
    free = [number(r.get("mem_free")) for r in log.perf if (number(r.get("mem_free")) or -1) >= 0]
    battery = [number(r.get("battery")) for r in log.perf if number(r.get("battery")) is not None]
    played, hot = 0.0, None
    for row in log.perf:
        if row.get("hot") == "1" and hot is None:
            hot = played / 60
        played += number(row.get("s"), 0)
    clocks = []
    for row in log.perf:
        big = max(((number(now, 0), number(limit, 0)) for now, _, limit in (c.partition("/") for c in row.get("cpu_mhz", "").split(",")) if limit),
                  key=lambda pair: pair[1], default=None)
        if big:
            clocks.append(big)
    facts.update(hot=hot, warm=any((number(r.get("thermal")) or 0) >= 2 or (number(r.get("battery_c")) or 0) >= 42 for r in log.perf), free=min(free, default=None), saver=any("saver" in r.get("battery", "") for r in log.perf),
                 low_limit=any(limit < max(c[1] for c in clocks) * .9 for _, limit in clocks) if clocks else False)
    if heat:
        lines.append(f"батарея {heat[0]:.0f}→{heat[-1]:.0f} °C, максимум {max(heat):.0f}" + (f"; горячо с {hot:.0f}-й минуты" if hot is not None else ""))
    if clocks:
        lines.append(f"большие ядра в среднем {sum(c[0] for c in clocks) / len(clocks) / 1000:.2f} ГГц, предел "
                     f"{min(c[1] for c in clocks) / 1000:.2f}–{max(c[1] for c in clocks) / 1000:.2f}")
    if free:
        lines.append(f"свободной памяти не меньше {min(free):.0f} МБ")
    if battery:
        lines.append(f"заряд {battery[0]:.0f}→{battery[-1]:.0f} %")
    return lines, facts


def advice(log, table, facts):
    """The likely reasons, the heaviest first."""
    found = []
    game = {name: row for name, row in table.items() if name not in ("start", "loading", "cutscene", "menu") and row["s"] >= 10} or \
           {name: row for name, row in table.items() if row["s"] >= 10}
    if log.crash:
        found.append("Игра упала: " + log.crash)
    if log.exit and not re.search(r"closed itself|stopped by the user|package", log.exit):
        found.append("Прошлый запуск закончился так: " + log.exit[:160])
    if log.verbose:
        found.append("Включён подробный журнал (файл verbose в папке HeroesV): он сам замедляет игру и раздувает лог; удалить его.")
    slow = max(game.items(), key=lambda item: item[1]["s"] * (1 if item[1]["frames"] / item[1]["s"] < 28 else 0), default=None)
    if slow and slow[1]["frames"] / slow[1]["s"] < 28:
        name, row = slow
        bound = row["bound"].most_common(1)[0][0]
        text = f"Медленно идёт {SCENES.get(name, name)}: {row['frames'] / row['s']:.0f} FPS, упор: {BOUNDS.get(bound, bound)}."
        share = {part: value / row["s"] for part, value in row["share"].items()}
        if bound == "mixed" and share.get("game"):
            text += f" Время кадра: расчёты игры {share['game'] + share['lock']:.0f} %"
            text += f", ожидание видеоядра и вывода кадра {share['present']:.0f} %." if share.get("present") else "."
            text += " Помогут и меньший масштаб картинки, и более простые тени и детализация."
        if bound == "gpu":
            text += " Поможет меньший масштаб картинки (port_render_scale) и более простая графика."
        elif bound.startswith("cpu-game"):
            text += " Масштаб картинки не поможет; помогают более простые тени и детализация."
        elif bound == "cpu-starved":
            text += " Фоновые программы или энергосбережение отнимают ядра."
        found.append(text)
    elif game and all(row["bound"].most_common(1)[0][0] == "limiter" for row in game.values()):
        found.append("Игра держит заданный предел FPS; если его мало, увеличить частоту кадров в настройках порта.")
    if facts.get("hot") is not None:
        found.append(f"Устройство нагрелось с {facts['hot']:.0f}-й минуты" + (", и система снизила частоту ядер." if facts.get("low_limit") else ".")
                     if facts["warm"] else f"Система снизила предел частоты ядер с {facts['hot']:.0f}-й минуты (нагрев корпуса или экономия энергии).")
    if facts.get("saver"):
        found.append("Включён режим энергосбережения.")
    if facts.get("free") is not None and facts["free"] < 250:
        found.append(f"Памяти почти нет (свободно {facts['free']:.0f} МБ): закрыть другие программы, уменьшить текстуры.")
    played = [cause for _, scene, cause in log.hitches if scene in game] or [cause for _, _, cause in log.hitches]     # the menu only counts alone
    if len(played) >= 5:
        cause, count = Counter(CAUSES.get(cause, cause) for cause in played).most_common(1)[0]
        found.append(f"Рывки чаще всего вызывает {cause} ({count} из {len(played)} записанных).")
    if log.stalls:
        found.append(f"Картинка замирала дольше 15 секунд: {log.stalls} раз.")
    return found or ["Явной причины в логе нет."]


def report(log):
    out = [f"== {log.name}: {log.header or 'шапки сеанса нет'}"]
    passport = log.passport
    if passport.get("renderer") or log.renderer:
        out.append(f"Рендерер {log.renderer or passport.get('renderer')}" + (f", {passport['driver']}" if passport.get("driver") else "")
                   + (f"; экран {passport['display']}, картинка {passport.get('picture', '?')}" if passport.get("display") else "")
                   + (f"; издание {passport['edition']}" if passport.get("edition") else ""))
    if log.changed:
        out.append("Не по умолчанию: " + ", ".join(f"{name}={value} ({standard or 'пусто'})" for name, (value, standard) in list(log.changed.items())[:14])
                   + (f" и ещё {len(log.changed) - 14}" if len(log.changed) > 14 else ""))
    if log.changes:
        out.append("Менялось в игре: " + "; ".join(log.changes[-6:]))
    if log.switches.strip(" /") and log.switches != "none / none":
        out.append("Флаги (папка HeroesV / издание): " + log.switches)
    if log.mods not in ("", "none"):
        out.append("Моды: " + log.mods)
    maps = list(dict.fromkeys(f"{s['map']} ({s.get('size', '?')}, день {s.get('day', '?')}, героев {s.get('heroes', '?')})"
                              for s in log.scenes if s.get("map") not in (None, "n/a")))
    if maps:
        out.append("Карта: " + "; ".join(maps[-2:]))
    table = scene_table(log)
    for name, row in sorted(table.items(), key=lambda item: -item[1]["s"]):
        if row["s"] < 5:
            continue
        bound, seconds = row["bound"].most_common(1)[0]
        out.append(f"  {SCENES.get(name, name):9} {row['s'] / 60:5.1f} мин  {row['frames'] / row['s']:5.1f} FPS"
                   + (f"  p99 {tail99(row['p99']):.0f} мс" if row["p99"] else "") + f"  рывков {row['hitches']}"
                   + (f" (худший {row['worst']:.0f} мс)" if row["worst"] > 100 else "") + f"  упор: {BOUNDS.get(bound, bound)} {seconds / row['s'] * 100:.0f} %")
    if log.hitches:
        causes = Counter(CAUSES.get(cause, cause) for _, _, cause in log.hitches)
        out.append("Рывки по причинам: " + ", ".join(f"{cause} {count}" for cause, count in causes.most_common(5)))
    lines, facts = device_lines(log)
    if lines:
        out.append("Устройство: " + "; ".join(lines))
    out.append("Вывод:")
    out += [f"  {i}. {text}" for i, text in enumerate(advice(log, table, facts)[:5], 1)]
    return "\n".join(out)


def text_of(data):
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        return data.decode("cp1251", "replace")


def sources(path):
    if path.is_dir():
        for log in sorted(path.rglob("homm5*.log")):
            yield str(log.relative_to(path)), text_of(log.read_bytes())
    elif zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as archive:
            for name in sorted(archive.namelist()):
                if name.endswith(".log"):
                    yield name, text_of(archive.read(name))
                elif name == "device.txt":
                    yield name, text_of(archive.read(name))
    else:
        yield path.name, text_of(path.read_bytes())


def main(argv=None):
    parser = argparse.ArgumentParser(description="Краткий диагноз по логу Heroes V")
    parser.add_argument("paths", nargs="+", type=Path, help="homm5.log, ZIP отчёта или папка userdata")
    arguments = parser.parse_args(argv)
    shown = 0
    for path in arguments.paths:
        logs = []
        for name, text in sources(path):
            if name == "device.txt":
                print("== Устройство\n" + "\n".join("  " + line for line in text.splitlines() if line.strip()) + "\n")
            else:
                logs.append(Log(name, text))
        started = re.compile(r"started (\S+ \S+)")
        for log in sorted(logs, key=lambda log: (started.search(log.header or "") or [0, ""])[1], reverse=True):     # the last session first
            if not (log.perf or log.old or log.header or log.crash):
                continue
            print(report(log) + "\n")
            shown += 1
    if not shown:
        print("Логов Heroes V не найдено.")
    return 0 if shown else 1


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    raise SystemExit(main())
