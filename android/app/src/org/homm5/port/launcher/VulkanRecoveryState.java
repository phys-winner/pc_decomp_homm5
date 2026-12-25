package org.homm5.port.launcher;

import java.io.File;
import java.util.Properties;
import java.util.function.Consumer;

/** Port-local access to the launcher's one choices transaction and JVM monitor. */
public final class VulkanRecoveryState {
    private VulkanRecoveryState() { }

    public static Properties read(File directory) { return State.read(directory, State.CHOICES); }

    public static boolean update(File directory, Consumer<Properties> change) {
        return State.update(directory, State.CHOICES, change::accept);
    }
}
