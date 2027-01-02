package ai.hirsel.notescheck;

import android.app.Instrumentation;
import android.os.Bundle;
import android.view.accessibility.AccessibilityNodeInfo;
import static android.view.accessibility.AccessibilityNodeInfo.*;

public class Rows extends Instrumentation {
    @Override public void onCreate(Bundle args) { start(); }

    private AccessibilityNodeInfo find(String label) {
        AccessibilityNodeInfo root = getUiAutomation().getRootInActiveWindow();
        if (root == null) throw new AssertionError("No accessibility root");
        for (AccessibilityNodeInfo node : root.findAccessibilityNodeInfosByText(label)) {
            if (label.contentEquals(node.getContentDescription())) return node;
        }
        throw new AssertionError("Missing " + label);
    }

    @Override public void onStart() {
        Bundle result = new Bundle();
        try {
            android.accessibilityservice.AccessibilityServiceInfo info = getUiAutomation().getServiceInfo();
            info.flags |= android.accessibilityservice.AccessibilityServiceInfo.FLAG_REQUEST_TOUCH_EXPLORATION_MODE;
            getUiAutomation().setServiceInfo(info);
            getUiAutomation().waitForIdle(400,3000);
            for (String label : new String[]{"Note 1","Note 2"}) {
                AccessibilityNodeInfo node = find(label);
                if (!node.isAccessibilityFocused() && !node.performAction(ACTION_ACCESSIBILITY_FOCUS)) throw new AssertionError(label);
                getUiAutomation().waitForIdle(100,3000);
                AccessibilityNodeInfo focus = getUiAutomation().findFocus(FOCUS_ACCESSIBILITY);
                if (!node.equals(focus)) throw new AssertionError("Wrong focus for " + label);
                result.putString(label,focus.getContentDescription().toString());
            }
            if (!find("Notebook details").performAction(ACTION_CLICK)) throw new AssertionError("Click");
            getUiAutomation().waitForIdle(200,3000);
            result.putString("action",find("Close details").getContentDescription().toString());
            finish(-1,result);
        } catch (Throwable failure) {
            result.putString("failure",failure.toString());
            finish(1,result);
        }
    }
}
