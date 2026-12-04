package org.homm5.port;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.PopupWindow;
import android.widget.TextView;
import java.util.Locale;

/** A finger-only, read-only snapshot of the original resource tooltip, independent of UI scale. */
final class ResourcePanel {
    private final Activity activity;
    private final View anchor;
    private PopupWindow popup;
    private boolean swallowing;
    private final Runnable expire = this::hide;

    ResourcePanel(Activity activity, View anchor) { this.activity = activity; this.anchor = anchor; }

    static float validDpi(float dpi, int fallback) {
        return Float.isFinite(dpi) && dpi >= 80 && dpi <= 1000 ? dpi : Math.max(80, Math.min(1000, fallback));
    }

    private int mm(float value) {
        DisplayMetrics metrics = activity.getResources().getDisplayMetrics();
        return Math.round(value * validDpi(metrics.ydpi, metrics.densityDpi) / 25.4f);
    }

    static String amount(int value, boolean compact) {
        long magnitude = Math.abs((long)value);
        if (compact && magnitude >= 1000000) return String.format(Locale.ROOT, "%.1fm", value / 1000000.0);
        if (compact && magnitude >= 1000) return String.format(Locale.ROOT, "%.1fk", value / 1000.0);
        return Integer.toString(value);
    }

    void show(int[] values, boolean russian) {
        if (values == null || values.length != 14 || !anchor.isAttachedToWindow()
                || activity.isFinishing() || activity.isDestroyed()) return;
        hide();
        String[] names = russian ? new String[]{"Дерево", "Руда", "Ртуть", "Кристаллы", "Сера", "Самоцветы", "Золото"}
                : new String[]{"Wood", "Ore", "Mercury", "Crystal", "Sulfur", "Gems", "Gold"};
        // Heading uses the row format, so the income title starts after the stock column.
        StringBuilder text = new StringBuilder(String.format(Locale.ROOT, "%-9s %10s %s\n", "",
                russian ? "Запасы" : "Stock", russian ? "Доход в день" : "Daily income"));
        for (int i = 0; i < 7; ++i) {
            String income = amount(values[7 + i], i == 6);
            if (values[7 + i] >= 0) income = "+" + income;
            text.append(String.format(Locale.ROOT, "%-9s %10s %s%s", names[i], amount(values[i], i == 6),
                    income, russian ? "/день" : "/day"));
            if (i != 6) text.append('\n');
        }
        TextView label = new TextView(activity);
        label.setText(text);
        label.setTextColor(Color.rgb(255, 236, 195));
        label.setTypeface(Typeface.MONOSPACE);
        label.setTextSize(TypedValue.COMPLEX_UNIT_PX, mm(2.2f));
        label.setPadding(mm(2), mm(2), mm(2), mm(2));
        label.setLineSpacing(mm(1), 1);
        GradientDrawable background = new GradientDrawable();
        background.setColor(0xF2221C15);
        background.setCornerRadius(mm(1));
        background.setStroke(Math.max(1, mm(.2f)), 0xFFD8B771);
        label.setBackground(background);
        // Wrap within the surface on smaller phones; stock values remain exact except abbreviated gold.
        DisplayMetrics metrics = activity.getResources().getDisplayMetrics();
        int physicalWidth = Math.round(78 * validDpi(metrics.xdpi, metrics.densityDpi) / 25.4f);
        int width = Math.min(physicalWidth, Math.max(1, anchor.getWidth() - mm(4)));
        popup = new PopupWindow(label, width, android.view.ViewGroup.LayoutParams.WRAP_CONTENT, false);
        popup.setTouchable(false); // Activity consumes closing finger gestures; mouse/stylus keep their route.
        popup.setClippingEnabled(true);
        popup.showAtLocation(anchor, Gravity.TOP | Gravity.CENTER_HORIZONTAL, 0, mm(5));
        anchor.postDelayed(expire, 6000);
    }

    boolean finger(MotionEvent event) {
        if (event.getPointerCount() == 0) return false;
        boolean finger = event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER;
        if (event.getActionMasked() == MotionEvent.ACTION_DOWN && popup != null) {
            hide();
            swallowing = finger;
        }
        if (!finger) return false;
        boolean consumed = swallowing;
        if (event.getActionMasked() == MotionEvent.ACTION_UP || event.getActionMasked() == MotionEvent.ACTION_CANCEL)
            swallowing = false;
        return consumed;
    }

    void cancel() { hide(); swallowing = false; }

    void hide() {
        anchor.removeCallbacks(expire);
        if (popup != null) { popup.dismiss(); popup = null; }
    }
}
