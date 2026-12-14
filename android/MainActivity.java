package dev.sticks3.bridge;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.*;
import android.bluetooth.le.*;
import android.content.*;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.*;
import android.provider.OpenableColumns;
import android.text.InputType;
import android.view.ViewGroup;
import android.widget.*;
import org.json.*;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class MainActivity extends Activity {
    private static final UUID SERVICE = UUID.fromString("423a17d0-4098-49f4-9c19-f301c6928d71");
    private static final UUID ANSWER = UUID.fromString("423a17d1-4098-49f4-9c19-f301c6928d71");
    private static final UUID FILE = UUID.fromString("423a17d2-4098-49f4-9c19-f301c6928d71");
    private static final UUID QUESTION = UUID.fromString("423a17d3-4098-49f4-9c19-f301c6928d71");
    private static final int QUESTION_LIMIT = 240;
    private static final int PICK_IR = 3, SAVE_IR = 4, IR_LIMIT = 32768;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final ArrayDeque<byte[]> packets = new ArrayDeque<>();
    private BluetoothLeScanner scanner;
    private ScanCallback activeScan;
    private BluetoothDevice device;
    private BluetoothGatt gatt;
    private BluetoothGattCharacteristic answerChannel;
    private BluetoothGattCharacteristic fileChannel;
    private BluetoothGattCharacteristic questionChannel;
    private boolean scanning;
    private boolean requesting;
    private boolean bonded;
    private boolean readingQuestion;
    private boolean destroyed;
    private boolean discovering;
    private Runnable pendingIr;
    private final ByteArrayOutputStream incomingQuestion = new ByteArrayOutputStream();
    private TextView status;
    private TextView answer;
    private EditText apiKey;
    private EditText model;
    private EditText prompt;
    private Button submit;
    private Button connect;
    private Button uploadIr;
    private Button downloadIr;
    private String irOperation;
    private long irReplyDeadline;
    private String exportName;
    private final ByteArrayOutputStream incomingFile = new ByteArrayOutputStream();
    private byte[] exportData;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().setStatusBarColor(0xff171421);
        getWindow().setNavigationBarColor(0xff171421);
        LinearLayout form = new LinearLayout(this);
        form.setOrientation(LinearLayout.VERTICAL);
        form.setBackgroundColor(0xff171421);
        form.setPadding(dp(22), dp(28), dp(22), dp(20));
        TextView title = new TextView(this);
        title.setText("StickS3 AI");
        title.setTextSize(30);
        title.setTextColor(0xffeee6fd);
        form.addView(title);

        status = new TextView(this);
        status.setText("Открой Bluetooth AI на StickS3");
        status.setTextColor(0xffcdbee9);
        form.addView(status);
        connect = new Button(this);
        connect.setText("Подключить StickS3");
        connect.setOnClickListener(v -> beginScan());
        form.addView(connect);

        uploadIr = new Button(this);
        uploadIr.setText("Загрузить .ir на StickS3");
        uploadIr.setEnabled(false);
        uploadIr.setOnClickListener(v -> openFilePicker(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK_IR));
        form.addView(uploadIr);
        downloadIr = new Button(this);
        downloadIr.setText("Скачать .ir со StickS3");
        downloadIr.setEnabled(false);
        downloadIr.setOnClickListener(v -> beginIr("LIST", null, null));
        form.addView(downloadIr);

        apiKey = input(form, "Ключ OpenRouter", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        apiKey.setSaveEnabled(false);
        model = input(form, "Модель OpenRouter", InputType.TYPE_CLASS_TEXT);
        model.setText("openrouter/free");
        prompt = input(form, "Вопрос", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        prompt.setMinLines(3);

        submit = new Button(this);
        submit.setText("Спросить и отправить на StickS3");
        submit.setEnabled(false);
        submit.setOnClickListener(v -> ask());
        form.addView(submit);
        answer = new TextView(this);
        answer.setTextSize(16);
        answer.setTextIsSelectable(true);
        form.addView(answer);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(form);
        setContentView(scroll);
    }

    private int dp(int size) {
        return Math.round(size * getResources().getDisplayMetrics().density);
    }

    private EditText input(LinearLayout form, String hint, int type) {
        EditText field = new EditText(this);
        field.setHint(hint);
        field.setInputType(type);
        form.addView(field, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return field;
    }

    private void beginScan() {
        if (destroyed || scanning) return;
        if (checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN) != PackageManager.PERMISSION_GRANTED ||
            checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT}, 1);
            return;
        }
        try {
            BluetoothManager manager = getSystemService(BluetoothManager.class);
            BluetoothAdapter adapter = manager == null ? null : manager.getAdapter();
            if (adapter == null || !adapter.isEnabled()) {
                status.setText("Включи Bluetooth на телефоне");
                return;
            }
            closeGatt();
            scanner = adapter.getBluetoothLeScanner();
            if (scanner == null) {
                status.setText("Bluetooth недоступен");
                return;
            }
            scanning = true;
            activeScan = new StickScan();
            connect.setEnabled(false);
            status.setText("Поиск StickS3…");
            scanner.startScan(List.of(new ScanFilter.Builder().setServiceUuid(new ParcelUuid(SERVICE)).build()),
                    new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), activeScan);
            ui.postDelayed(scanTimeout, 12000);
        } catch (IllegalStateException | SecurityException error) {
            stopScan();
            connect.setEnabled(true);
            status.setText("Проверь Bluetooth и разрешение «Устройства поблизости»");
        }
    }

    private final Runnable scanTimeout = () -> {
        if (scanning) {
            stopScan();
            connect.setEnabled(true);
            status.setText("StickS3 не найден. Открой Bluetooth AI на устройстве");
        }
    };

    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(code, permissions, results);
        if (code == 1 && results.length == 2 && results[0] == 0 && results[1] == 0) {
            beginScan();
        }
    }

    private final class StickScan extends ScanCallback {
        @Override public void onScanResult(int type, ScanResult result) {
            ui.post(() -> {
                if (activeScan != this || destroyed) return;
                stopScan();
                status.setText("Подключение. Подтверди сопряжение, если Android спросит");
                device = result.getDevice();
                try {
                    BluetoothGatt selected = device.connectGatt(MainActivity.this, false, callbacks, BluetoothDevice.TRANSPORT_LE);
                    if (selected == null) { disconnected(); return; }
                    gatt = selected;
                    ui.postDelayed(() -> {
                        if (gatt == selected && answerChannel == null) disconnected();
                    }, 15000);
                } catch (IllegalStateException | SecurityException error) { disconnected(); }
            });
        }
        @Override public void onScanFailed(int code) {
            ui.post(() -> {
                if (activeScan != this || destroyed) return;
                stopScan();
                connect.setEnabled(true);
                status.setText("Ошибка поиска Bluetooth");
            });
        }
    }

    private final BluetoothGattCallback callbacks = new BluetoothGattCallback() {
        @Override public void onConnectionStateChange(BluetoothGatt current, int error, int state) {
            ui.post(() -> {
                if (destroyed || current != gatt) return;
                if (error == BluetoothGatt.GATT_SUCCESS && state == BluetoothProfile.STATE_CONNECTED) {
                    discoverServices(current);
                } else if (state == BluetoothProfile.STATE_DISCONNECTED || error != BluetoothGatt.GATT_SUCCESS) {
                    disconnected();
                }
            });
        }

        @Override public void onServicesDiscovered(BluetoothGatt current, int error) {
            ui.post(() -> {
                if (destroyed || current != gatt || !discovering) return;
                discovering = false;
                ui.removeCallbacks(gattTimeout);
                BluetoothGattService service = current.getService(SERVICE);
                if (error != BluetoothGatt.GATT_SUCCESS || service == null) { disconnected(); return; }
                answerChannel = service.getCharacteristic(ANSWER);
                fileChannel = service.getCharacteristic(FILE);
                questionChannel = service.getCharacteristic(QUESTION);
                if (answerChannel == null) { disconnected(); return; }
                connect.setEnabled(true);
                try {
                    if (device.getBondState() == BluetoothDevice.BOND_NONE) device.createBond();
                    waitForBond(current, 30);
                } catch (IllegalStateException | SecurityException failure) { disconnected(); }
            });
        }

        @Override public void onServiceChanged(BluetoothGatt current) {
            ui.post(() -> refreshServices(current));
        }

        @Override public void onCharacteristicWrite(BluetoothGatt current, BluetoothGattCharacteristic characteristic, int error) {
            ui.post(() -> {
                if (current != gatt || packets.isEmpty()) return;
                ui.removeCallbacks(gattTimeout);
                if (error == BluetoothGatt.GATT_SUCCESS) {
                    packets.removeFirst();
                    writeNext();
                } else {
                    packets.clear();
                    finishTransfer("Bluetooth не принял данные. Проверь сопряжение");
                }
            });
        }

        @Override public void onCharacteristicRead(BluetoothGatt current, BluetoothGattCharacteristic characteristic, byte[] value, int error) {
            if (Build.VERSION.SDK_INT >= 33) ui.post(() -> readBluetooth(current, characteristic, value, error));
        }

        @SuppressWarnings("deprecation")
        @Override public void onCharacteristicRead(BluetoothGatt current, BluetoothGattCharacteristic characteristic, int error) {
            if (Build.VERSION.SDK_INT < 33) {
                byte[] value = characteristic.getValue();
                ui.post(() -> readBluetooth(current, characteristic, value, error));
            }
        }
    };

    private void refreshServices(BluetoothGatt current) {
        if (destroyed || current != gatt || discovering) return;
        if (requesting || readingQuestion || irOperation != null || !packets.isEmpty()) {
            ui.postDelayed(() -> refreshServices(current), 300);
            return;
        }
        bonded = false;
        submit.setEnabled(false);
        setIrEnabled(false);
        discoverServices(current);
    }

    private void discoverServices(BluetoothGatt current) {
        try {
            discovering = current.discoverServices();
            if (discovering) armGattTimeout();
            else disconnected();
        } catch (IllegalStateException | SecurityException failure) { disconnected(); }
    }

    private final Runnable gattTimeout = () -> {
        if (destroyed || gatt == null) return;
        disconnected();
        status.setText("StickS3 не ответил по Bluetooth. Подключись снова");
    };

    private void armGattTimeout() {
        ui.removeCallbacks(gattTimeout);
        ui.postDelayed(gattTimeout, 8000);
    }

    private void waitForBond(BluetoothGatt current, int checks) {
        if (destroyed || current != gatt) return;
        try {
            if (device.getBondState() == BluetoothDevice.BOND_BONDED) {
                bonded = true;
                submit.setEnabled(!requesting);
                setIrEnabled(!requesting);
                status.setText(questionChannel == null ? "StickS3 подключён. Для вопросов со стика нужна новая прошивка" : "StickS3 подключён");
            } else if (checks > 0) ui.postDelayed(() -> waitForBond(current, checks - 1), 500);
            else {
                disconnected();
                status.setText("Подключись ещё раз и подтверди сопряжение");
            }
        } catch (IllegalStateException | SecurityException failure) { disconnected(); }
    }

    private void stopScan() {
        ui.removeCallbacks(scanTimeout);
        ScanCallback stopped = activeScan;
        activeScan = null;
        if (stopped != null && scanner != null) {
            try { scanner.stopScan(stopped); } catch (IllegalStateException | SecurityException ignored) { }
        }
        scanning = false;
    }

    private void closeGatt() {
        ui.removeCallbacks(gattTimeout);
        ui.removeCallbacks(retryIrRead);
        if (gatt != null) {
            try { gatt.close(); } catch (IllegalStateException | SecurityException ignored) { }
        }
        gatt = null;
        answerChannel = null;
        fileChannel = null;
        questionChannel = null;
        bonded = false;
        discovering = false;
        readingQuestion = false;
        pendingIr = null;
        incomingQuestion.reset();
        irOperation = null;
        packets.clear();
        submit.setEnabled(false);
        setIrEnabled(false);
    }

    private void disconnected() {
        closeGatt();
        if (!destroyed) {
            connect.setEnabled(true);
            status.setText("Связь со StickS3 потеряна");
        }
    }

    private void ask() {
        ask(prompt.getText().toString().trim(), false);
    }

    private void ask(String question, boolean fromStick) {
        if (destroyed || !bonded || requesting || readingQuestion || irOperation != null || !packets.isEmpty()) return;
        String key = apiKey.getText().toString().trim();
        String slug = model.getText().toString().trim();
        if (key.isEmpty() || slug.isEmpty() || question.isEmpty()) {
            String message = "Введи ключ OpenRouter, модель и вопрос";
            status.setText(message);
            if (fromStick && answerChannel != null) transfer(message);
            return;
        }
        BluetoothGatt requestGatt = gatt;
        requesting = true;
        submit.setEnabled(false);
        setIrEnabled(false);
        status.setText("Запрос к OpenRouter…");
        worker.submit(() -> {
            try {
                String result = complete(key, slug, question);
                ui.post(() -> {
                    if (destroyed) return;
                    requesting = false;
                    answer.setText(result);
                    if (gatt == requestGatt && bonded && answerChannel != null) transfer(result);
                    else finishTransfer("Ответ получен. Соединение со StickS3 изменилось");
                });
            } catch (Exception error) {
                ui.post(() -> {
                    if (destroyed) return;
                    requesting = false;
                    String message = error instanceof IllegalStateException ? error.getMessage() : "Не удалось получить ответ OpenRouter";
                    if (fromStick && gatt == requestGatt && bonded && answerChannel != null) transfer(message);
                    else finishTransfer(message);
                });
            }
        });
    }

    private final Runnable questionPoll = new Runnable() {
        @Override public void run() {
            if (destroyed) return;
            if (bonded && questionChannel != null && !readingQuestion && !requesting && irOperation == null && packets.isEmpty()) {
                readingQuestion = readGatt(questionChannel);
            }
            ui.postDelayed(this, 750);
        }
    };

    private boolean readGatt(BluetoothGattCharacteristic channel) {
        try {
            if (gatt == null || channel == null || !gatt.readCharacteristic(channel)) return false;
            armGattTimeout();
            return true;
        }
        catch (IllegalStateException | SecurityException failure) { return false; }
    }

    private void readBluetooth(BluetoothGatt current, BluetoothGattCharacteristic channel, byte[] value, int error) {
        if (destroyed || current != gatt) return;
        if (QUESTION.equals(channel.getUuid()) && readingQuestion) {
            ui.removeCallbacks(gattTimeout);
            readQuestion(value, error);
        } else if (FILE.equals(channel.getUuid()) && irOperation != null && packets.isEmpty()) {
            ui.removeCallbacks(gattTimeout);
            readIr(value, error);
        }
    }

    private void readQuestion(byte[] value, int error) {
        if (!readingQuestion) return;
        if (error == BluetoothGatt.GATT_SUCCESS && value != null && value.length > 0) {
            if (value[0] == 'S') incomingQuestion.reset();
            if (value[0] == 'S' || (value[0] == 'D' && incomingQuestion.size() > 0)) {
                if (incomingQuestion.size() + value.length - 1 <= QUESTION_LIMIT) {
                    incomingQuestion.write(value, 1, value.length - 1);
                    if (readGatt(questionChannel)) return;
                }
            } else if (value[0] == 'E' && incomingQuestion.size() > 0) {
                String question = new String(incomingQuestion.toByteArray(), StandardCharsets.UTF_8).trim();
                readingQuestion = false;
                incomingQuestion.reset();
                prompt.setText(question);
                ask(question, true);
                startPendingIr();
                return;
            }
        }
        readingQuestion = false;
        incomingQuestion.reset();
        startPendingIr();
    }

    private static String complete(String key, String model, String question) throws Exception {
        JSONObject request = new JSONObject();
        request.put("model", model);
        request.put("max_tokens", 300);
        request.put("messages", new JSONArray()
                .put(new JSONObject().put("role", "system").put("content", "Reply in the user's language in at most 90 words. Plain text, no markup."))
                .put(new JSONObject().put("role", "user").put("content", question)));
        HttpURLConnection connection = (HttpURLConnection) new URL("https://openrouter.ai/api/v1/chat/completions").openConnection();
        try {
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(12000);
            connection.setReadTimeout(60000);
            connection.setRequestMethod("POST");
            connection.setRequestProperty("Authorization", "Bearer " + key);
            connection.setRequestProperty("Content-Type", "application/json");
            connection.setDoOutput(true);
            try (var output = connection.getOutputStream()) {
                output.write(request.toString().getBytes(StandardCharsets.UTF_8));
            }
            int code = connection.getResponseCode();
            if (code != 200) throw new IllegalStateException("OpenRouter вернул HTTP " + code);
            try (InputStream input = connection.getInputStream()) {
                ByteArrayOutputStream body = new ByteArrayOutputStream();
                byte[] buffer = new byte[4096];
                int count;
                while ((count = input.read(buffer)) != -1) {
                    if (body.size() + count > 65536) throw new IllegalStateException("Ответ OpenRouter слишком длинный");
                    body.write(buffer, 0, count);
                }
                String json = new String(body.toByteArray(), StandardCharsets.UTF_8);
                return new JSONObject(json).getJSONArray("choices").getJSONObject(0)
                        .getJSONObject("message").getString("content");
            }
        } finally {
            connection.disconnect();
        }
    }

    private void transfer(String result) {
        StringBuilder text = new StringBuilder();
        int size = 0;
        for (int i = 0; i < result.length();) {
            int codepoint = result.codePointAt(i);
            String next = new String(Character.toChars(codepoint));
            size += next.getBytes(StandardCharsets.UTF_8).length;
            if (size > 1196) { text.append('…'); break; }
            text.append(next);
            i += Character.charCount(codepoint);
        }
        byte[] bytes = text.toString().getBytes(StandardCharsets.UTF_8);
        packets.clear();
        packets.addLast(new byte[]{'S'});
        for (int i = 0; i < bytes.length; i += 19) {
            int count = Math.min(19, bytes.length - i);
            byte[] packet = new byte[count + 1];
            packet[0] = 'D';
            System.arraycopy(bytes, i, packet, 1, count);
            packets.addLast(packet);
        }
        packets.addLast(new byte[]{'E'});
        submit.setEnabled(false);
        setIrEnabled(false);
        status.setText("Передача ответа…");
        writeNext();
    }

    @SuppressWarnings("deprecation") private void writeNext() {
        if (packets.isEmpty()) {
            if (irOperation != null) {
                irReplyDeadline = SystemClock.elapsedRealtime() + 15000;
                if (!readGatt(fileChannel)) finishTransfer("Не удалось прочитать данные StickS3");
            } else finishTransfer("Ответ на StickS3. B на устройстве листает текст");
            return;
        }
        BluetoothGattCharacteristic channel = irOperation == null ? answerChannel : fileChannel;
        boolean queued = false;
        try {
            if (gatt != null && channel != null && Build.VERSION.SDK_INT >= 33) {
                queued = gatt.writeCharacteristic(channel, packets.peekFirst(), BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) == 0;
            } else if (gatt != null && channel != null) {
                channel.setValue(packets.peekFirst());
                queued = gatt.writeCharacteristic(channel);
            }
        } catch (IllegalStateException | SecurityException ignored) { }
        if (queued) armGattTimeout();
        else finishTransfer("Bluetooth не принял данные");
    }

    private void setIrEnabled(boolean enabled) {
        uploadIr.setEnabled(enabled && bonded && fileChannel != null);
        downloadIr.setEnabled(enabled && bonded && fileChannel != null);
    }

    private void finishTransfer(String message) {
        ui.removeCallbacks(retryIrRead);
        packets.clear();
        irOperation = null;
        status.setText(message);
        submit.setEnabled(bonded && answerChannel != null && !requesting);
        setIrEnabled(!requesting);
    }

    private void queueFileChunks(int type, byte[] data) {
        for (int i = 0; i < data.length; i += 19) {
            int count = Math.min(19, data.length - i);
            byte[] packet = new byte[count + 1];
            packet[0] = (byte) type;
            System.arraycopy(data, i, packet, 1, count);
            packets.addLast(packet);
        }
    }

    private void beginIr(String operation, String name, byte[] data) {
        if (!bonded || fileChannel == null) {
            status.setText("Подключи StickS3 для передачи .ir");
            return;
        }
        if (readingQuestion) {
            if (pendingIr == null) pendingIr = () -> beginIr(operation, name, data);
            return;
        }
        if (requesting || irOperation != null || !packets.isEmpty()) {
            status.setText("Дождись завершения текущей операции Bluetooth");
            return;
        }
        irOperation = operation;
        incomingFile.reset();
        exportName = name;
        setIrEnabled(false);
        submit.setEnabled(false);
        status.setText("Передача .ir по Bluetooth…");
        packets.addLast(new byte[]{'S'});
        if (name != null) queueFileChunks('N', name.getBytes(StandardCharsets.UTF_8));
        if (data != null) queueFileChunks('D', data);
        packets.addLast(new byte[]{(byte) (operation.equals("PUT") ? 'E' : operation.equals("GET") ? 'G' : 'L')});
        writeNext();
    }

    private void startPendingIr() {
        Runnable start = pendingIr;
        pendingIr = null;
        if (start != null) start.run();
    }

    private final Runnable retryIrRead = () -> {
        if (irOperation == null) return;
        if (SystemClock.elapsedRealtime() >= irReplyDeadline) {
            finishTransfer("StickS3 не завершил обработку .ir. Проверь список файлов");
        } else if (!readGatt(fileChannel)) {
            finishTransfer("Чтение прервано");
        }
    };

    private void readIr(byte[] value, int error) {
        if (error != BluetoothGatt.GATT_SUCCESS || value == null || value.length == 0) {
            finishTransfer("Ошибка чтения по Bluetooth");
        } else if (value[0] == 'P') {
            ui.postDelayed(retryIrRead, 200);
        } else if (value[0] == 'D') {
            if (incomingFile.size() + value.length - 1 > IR_LIMIT) { finishTransfer("Файл слишком большой"); return; }
            incomingFile.write(value, 1, value.length - 1);
            if (!readGatt(fileChannel)) finishTransfer("Чтение прервано");
        } else if (value[0] == 'K' && irOperation.equals("PUT")) {
            finishTransfer("Файл сохранён на StickS3");
        } else if (value[0] == 'E' && irOperation.equals("GET") && incomingFile.size() > 0) {
            exportData = incomingFile.toByteArray();
            finishTransfer("Выбери папку для сохранения");
            openFilePicker(new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                    .setType("application/octet-stream").putExtra(Intent.EXTRA_TITLE, exportName), SAVE_IR);
        } else if (value[0] == 'E' && irOperation.equals("LIST")) {
            String listing = new String(incomingFile.toByteArray(), StandardCharsets.UTF_8).trim();
            finishTransfer(listing.isEmpty() ? "На StickS3 нет .ir файлов" : "Выбери файл");
            if (!listing.isEmpty()) {
                String[] names = listing.split("\n");
                new android.app.AlertDialog.Builder(this).setTitle("Файлы StickS3").setItems(names,
                        (dialog, index) -> beginIr("GET", names[index], null)).show();
            }
        } else finishTransfer("Файл не принят. Проверь формат, размер и имя");
    }

    private void openFilePicker(Intent intent, int request) {
        try {
            startActivityForResult(intent, request);
        } catch (ActivityNotFoundException | SecurityException failure) {
            if (request == SAVE_IR) exportData = null;
            status.setText("Системный выбор файлов недоступен");
        }
    }

    @Override protected void onActivityResult(int request, int result, Intent returned) {
        super.onActivityResult(request, result, returned);
        if (result != RESULT_OK || returned == null || returned.getData() == null) {
            if (request == SAVE_IR) exportData = null;
            return;
        }
        Uri file = returned.getData();
        if (request == PICK_IR) {
            BluetoothGatt selected = gatt;
            worker.submit(() -> readLocalIr(file, selected));
        } else if (request == SAVE_IR && exportData != null) {
            byte[] data = exportData;
            exportData = null;
            worker.submit(() -> {
                try (var output = getContentResolver().openOutputStream(file)) {
                    output.write(data);
                    postStatus("Файл сохранён");
                } catch (Exception failure) { postStatus("Не удалось сохранить файл"); }
            });
        }
    }

    private void readLocalIr(Uri file, BluetoothGatt selected) {
        try {
            String original = "remote.ir";
            try (Cursor metadata = getContentResolver().query(file, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                if (metadata != null && metadata.moveToFirst() && !metadata.isNull(0)) original = metadata.getString(0);
            }
            String stem = original.replaceFirst("(?i)\\.ir$", "").replaceAll("[^A-Za-z0-9_-]", "_");
            String name = stem.substring(0, Math.min(29, stem.length())) + ".ir";
            try (InputStream input = getContentResolver().openInputStream(file)) {
                ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                byte[] buffer = new byte[2048];
                int count;
                while ((count = input.read(buffer)) != -1) {
                    if (bytes.size() + count > IR_LIMIT) { postStatus("Максимум 32 КБ на .ir"); return; }
                    bytes.write(buffer, 0, count);
                }
                byte[] data = bytes.toByteArray();
                ui.post(() -> {
                    if (destroyed) return;
                    if (gatt != selected || !bonded) status.setText("Подключись к StickS3 и выбери файл снова");
                    else beginIr("PUT", name, data);
                });
            }
        } catch (Exception failure) { postStatus("Не удалось открыть файл"); }
    }

    private void postStatus(String message) {
        ui.post(() -> { if (!destroyed) status.setText(message); });
    }

    @Override protected void onResume() {
        super.onResume();
        ui.post(questionPoll);
    }

    @Override protected void onPause() {
        ui.removeCallbacks(questionPoll);
        super.onPause();
    }

    @Override protected void onDestroy() {
        destroyed = true;
        stopScan();
        closeGatt();
        ui.removeCallbacksAndMessages(null);
        worker.shutdownNow();
        super.onDestroy();
    }
}
