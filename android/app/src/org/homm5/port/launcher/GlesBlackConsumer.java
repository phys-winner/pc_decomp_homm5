package org.homm5.port.launcher;

import android.content.Context;
import android.widget.Toast;
import java.io.File;

/** Heroes V's edition-local black-frame report, consumed through the base's renderer policy. */
public final class GlesBlackConsumer {
    private GlesBlackConsumer() { }

    public static void consume(Context context, String edition, File marker, PortHooks hooks) {
        if (!marker.isFile()) return;
        Spec spec = Spec.get(context);
        Spec.Distribution d = spec.distribution(edition);
        if (d == null) return;
        // Do not call Renderers.chosen here: it invokes the hook that brought us here.
        String chosen = State.get(context, State.CHOICES, Renderers.key(d), spec.defaultMode);
        if ("gles".equals(chosen)) {
            // An unfinished check is not evidence against Vulkan. Wait for the next choice read.
            if (Probe.running(context) || Probe.report(context) == null) return;
            for (Renderers.Status status : Renderers.evaluate(context, spec, d, Gpu.get(context), false)) {
                if (!"vulkan".equals(status.mode.id) || !status.available || !status.verified) continue;
                Renderers.choose(context, d, hooks, "vulkan");
                if (!"vulkan".equals(State.get(context, State.CHOICES, Renderers.key(d), ""))) return;
                boolean ru = context.getResources().getConfiguration().getLocales().get(0).getLanguage().equals("ru");
                String title = Texts.of(context, d.title);
                Toast.makeText(context, ru
                    ? "В прошлый раз OpenGL ES показывал только чёрные кадры. " + title
                        + " переключена на Vulkan. Вы можете изменить это в настройке рендерера."
                    : "OpenGL ES showed only black frames last time; switched " + title
                        + " to Vulkan. You can change it back in the renderer setting.", Toast.LENGTH_LONG).show();
                break;
            }
        }
        // Also consume stale reports after a manual choice, or when Vulkan is unusable.
        if (!marker.delete()) android.util.Log.w("HeroesV", "cannot remove " + marker);
    }
}
