package ai.hirsel.notescheck;

import android.inputmethodservice.InputMethodService;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;

public class Compose extends InputMethodService {
    @Override public boolean onEvaluateInputViewShown() { return true; }

    @Override public View onCreateInputView() {
        LinearLayout keys = new LinearLayout(this);
        for (String value : new String[]{"か","かな","仮名","🌱"}) {
            Button key = new Button(this);
            key.setText(value);
            key.setOnClickListener(v -> {
                if (!"ai.hirsel.notes".equals(getCurrentInputEditorInfo().packageName)) return;
                if (value.startsWith("か")) getCurrentInputConnection().setComposingText(value,1);
                else getCurrentInputConnection().commitText(value,1);
            });
            keys.addView(key,new LinearLayout.LayoutParams(0,200,1));
        }
        return keys;
    }
}
