package org.homm5.port.launcher;

import android.app.Activity;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.util.LinkedHashMap;
import java.util.Map;
import org.homm5.port.ReportShare;

/** Heroes V's "Send report" below the edition cards: a ZIP with the logs for a complaint, handed to the app
 *  the player picks. In the launcher's package for its texts and buttons (LauncherHooks.addLauncherActions). */
public final class ReportButton {
    /** In the order of Texts.LANGUAGES: en, ru, de, pl, fr, it, es, cs. */
    static final String[] BUTTON = {"Send report", "Отправить отчёт", "Bericht senden", "Wyślij raport", "Envoyer un rapport",
        "Invia rapporto", "Enviar informe", "Odeslat hlášení"};
    static final String[] HINT = {
        "The game stutters or crashed? This packs the logs of all editions, the settings and the device's facts into a ZIP, without saves, names or addresses. You choose where to send it.",
        "Игра тормозит или вылетела? Кнопка соберёт в ZIP журналы всех изданий, настройки и сведения об устройстве — без сохранений, имён и адресов. Куда отправить, решаете вы.",
        "Das Spiel ruckelt oder ist abgestürzt? Hier entsteht ein ZIP mit den Protokollen aller Editionen, den Einstellungen und Gerätedaten – ohne Spielstände, Namen und Adressen. Wohin es geht, entscheiden Sie.",
        "Gra się zacina lub zakończyła się awarią? Powstanie plik ZIP z dziennikami wszystkich wydań, ustawieniami i danymi urządzenia – bez zapisów, nazw i adresów. Sami wybieracie, dokąd go wysłać.",
        "Le jeu saccade ou a planté ? Un ZIP est créé avec les journaux de toutes les éditions, les réglages et les caractéristiques de l'appareil, sans sauvegardes, noms ni adresses. Vous choisissez où l'envoyer.",
        "Il gioco va a scatti o si è chiuso? Viene creato uno ZIP con i registri di tutte le edizioni, le impostazioni e i dati del dispositivo, senza salvataggi, nomi o indirizzi. Scegli tu dove inviarlo.",
        "¿El juego va a tirones o se cerró? Se crea un ZIP con los registros de todas las ediciones, los ajustes y los datos del dispositivo, sin partidas guardadas, nombres ni direcciones. Tú eliges adónde enviarlo.",
        "Hra se zasekává nebo spadla? Vytvoří se ZIP se záznamy všech edic, nastavením a údaji o zařízení – bez uložených her, jmen a adres. Kam ho odešlete, je na vás."};
    static final String[] FAILED = {"The report could not be created.", "Не удалось собрать отчёт.", "Der Bericht konnte nicht erstellt werden.",
        "Nie udało się utworzyć raportu.", "Impossible de créer le rapport.", "Impossibile creare il rapporto.", "No se pudo crear el informe.",
        "Hlášení se nepodařilo vytvořit."};

    private ReportButton() { }

    public static void add(Activity activity, LinearLayout parent) {
        Ui ui = new Ui(activity);
        int language = Texts.column(activity);
        LinearLayout card = ui.card(parent);
        TextView[] button = new TextView[1];
        button[0] = ui.button(Texts.pick(language, BUTTON), Ui.SECONDARY, () -> send(activity, button[0]));
        card.addView(ui.buttons(button[0]));
        card.addView(ui.label(Texts.pick(language, HINT), 12, ui.muted));
    }

    private static void send(Activity activity, TextView button) {
        CharSequence title = button.getText();
        button.setText("…");
        Ui.enable(button, false);
        new Thread(() -> {
            File report = null;
            try { report = ReportShare.create(activity, games(activity), facts(activity)); }
            catch (IOException | RuntimeException e) { android.util.Log.w("HeroesV", "report: " + e); }
            File ready = report;
            activity.runOnUiThread(() -> {
                button.setText(title);
                Ui.enable(button, true);
                if (activity.isFinishing() || activity.isDestroyed()) return;
                try {
                    if (ready == null) throw new IOException("no report");
                    activity.startActivity(ReportShare.share(activity, ready));
                } catch (IOException | RuntimeException e) {
                    Toast.makeText(activity, Texts.pick(Texts.column(activity), FAILED), Toast.LENGTH_LONG).show();
                }
            });
        }, "report").start();
    }

    private static Map<String, File> games(Activity activity) {
        Map<String, File> games = new LinkedHashMap<>();
        for (Spec.Distribution d : Spec.get(activity).distributions) games.put(d.id, Launch.folder(activity, d.id, "game"));
        return games;
    }

    /** What the launcher knows: the GPU and its drivers, and each edition's renderer, options and last end. */
    private static String facts(Activity activity) {
        Spec spec = Spec.get(activity);
        PortHooks hooks = PortHooks.of(activity);
        Gpu gpu = Gpu.get(activity);
        StringBuilder text = new StringBuilder("gpu=" + gpu.renderer + " (" + gpu.vendor + ") gles=" + gpu.glesDriver
            + " vulkan=" + Gpu.version(gpu.vulkan) + " s3tc=" + gpu.s3tc + " etc2=" + gpu.etc2 + " astc=" + gpu.astc
            + "\nlauncher_language=" + Texts.language(activity) + "\n");
        for (Spec.Distribution d : spec.distributions) {
            text.append('[').append(d.id).append("] renderer=").append(Renderers.chosen(activity, spec, d, hooks));
            for (Spec.Option option : spec.options(d.id)) {
                String value = Launch.option(activity, option);
                /* The LAN peers are other people's addresses. */
                text.append(' ').append(option.key).append('=').append("lan_peers".equals(option.key) ? value == null || value.isEmpty() ? "0" : "set" : value);
            }
            String exit = Launch.lastExit(activity, d);
            text.append(" last_exit=").append(exit == null || exit.isEmpty() ? "none" : exit.replace('\n', ' ')).append('\n');
        }
        return text.toString();
    }
}
