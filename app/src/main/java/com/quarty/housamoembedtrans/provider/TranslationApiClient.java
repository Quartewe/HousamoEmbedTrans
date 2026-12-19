package com.quarty.housamoembedtrans.provider;

import com.quarty.housamoembedtrans.BuildConfig;
import com.quarty.housamoembedtrans.util.IoUtils;

import com.quarty.housamoembedtrans.logging.Log;
import android.os.SystemClock;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.UnsupportedEncodingException;
import java.net.HttpURLConnection;
import java.net.ProtocolException;
import java.net.SocketException;
import java.net.SocketTimeoutException;
import java.net.URI;
import java.net.URLEncoder;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/** Provider transport. Translation semantics and validation live in the executor. */
public final class TranslationApiClient {
    private static final String TAG = "HET.TranslationApi";
    private static final int CONNECT_TIMEOUT_MS = 30_000;
    private static final int MODEL_READ_TIMEOUT_MS = 60_000;
    private static final int TRANSLATION_READ_TIMEOUT_MS = 300_000;
    private static final int MAX_MODEL_RESPONSE_BYTES = 4 * 1024 * 1024;
    /** Bounds a hostile or broken catalog that keeps returning page tokens. */
    private static final int MAX_MODEL_LIST_PAGES = 100;
    private static final int MAX_ERROR_RESPONSE_BYTES = 4 * 1024 * 1024;
    private static final int MAX_TRANSLATION_RESPONSE_BYTES = 32 * 1024 * 1024;
    private static final long RETRY_BASE_DELAY_MS = 1_000L;
    private static final long RETRY_MAX_DELAY_MS = 8_000L;
    private static final long WAIT_LOG_INTERVAL_SECONDS = 30L;
    private static final AtomicLong TRACE_SEQUENCE = new AtomicLong();

    /** One transport thread writes; the wait logger only reads diagnostics. */
    private static final class StreamTrace {
        final long id = TRACE_SEQUENCE.incrementAndGet();
        final long startedAt = SystemClock.elapsedRealtime();
        volatile String phase = "attempt_callback";
        volatile long lines;
        volatile long events;
        volatile long textChars;
        volatile long lastLineAt;
        volatile boolean terminalSeen;
        private long bodyRecord;
        private final boolean logBodies;

        StreamTrace(boolean logBodies) {
            this.logBodies = logBodies;
        }

        /** JSON-quoted chunks preserve newlines without losing logcat prefixes. */
        void body(String kind, String value, String secret) {
            if (!logBodies) {
                return;
            }
            String safe = redactSecret(value, secret);
            long record = ++bodyRecord;
            int offset = 0;
            int part = 0;
            do {
                // Even six-byte JSON escapes stay below logcat's entry limit.
                int end = Math.min(offset + 400, safe.length());
                if (end < safe.length() && Character.isHighSurrogate(safe.charAt(end - 1))) {
                    end--;
                }
                Log.i(TAG, "[API-BODY] call=" + id + " record=" + record
                    + " kind=" + kind + " part=" + (++part)
                    + " last=" + (end == safe.length())
                    + " data=" + JSONObject.quote(safe.substring(offset, end)));
                offset = end;
            } while (offset < safe.length());
        }

        void log(String event) {
            long now = SystemClock.elapsedRealtime();
            Log.i(TAG, "[API-TRACE] call=" + id + " " + event
                + " phase=" + phase + " elapsedMs=" + (now - startedAt)
                + " elapsed=" + formatElapsed(now - startedAt)
                + " lines=" + lines + " events=" + events
                + " textChars=" + textChars + " terminal=" + terminalSeen
                + " lastLineAgoMs=" + (lastLineAt == 0 ? -1 : now - lastLineAt));
        }

        void stage(String value) {
            phase = value;
            log("stage");
        }
    }
    private static final ScheduledExecutorService WAIT_LOGGER =
        Executors.newSingleThreadScheduledExecutor(runnable -> {
            Thread thread = new Thread(
                runnable,
                "HET-api-wait-logger"
            );
            thread.setDaemon(true);
            return thread;
        });

    /**
     * Injectable provider transport boundary. Production uses the real
     * HttpURLConnection implementation; host JUnit tests substitute a fake so
     * the full request/retry/write-back chains can run without Android
     * runtime or network access.
     */
    interface ProviderTransport {
        void streamTranslationAttempt(
            TranslationConfig config,
            String body,
            StreamListener listener,
            int attemptNumber
        ) throws Exception;

        /**
         * Cancellation-aware transport seam. Existing host transports may
         * keep implementing the four-argument method; production uses this
         * overload to bind the active HttpURLConnection to the executor's
         * cancellation handle.
         */
        default void streamTranslationAttempt(
            TranslationConfig config,
            String body,
            StreamListener listener,
            int attemptNumber,
            AttemptHandle cancellation
        ) throws Exception {
            streamTranslationAttempt(config, body, listener, attemptNumber);
        }

        /**
         * Generation attempts pass a task scope so OpenCode Go can reuse one
         * session id across retries. Older fakes may ignore the scope.
         */
        default void streamTranslationAttempt(
            TranslationConfig config,
            String body,
            StreamListener listener,
            int attemptNumber,
            AttemptHandle cancellation,
            String taskScope
        ) throws Exception {
            streamTranslationAttempt(
                config,
                body,
                listener,
                attemptNumber,
                cancellation
            );
        }

        JSONObject sendSummaryRequest(
            TranslationConfig config,
            String body
        ) throws Exception;

        /** Summary retries pass the same task scope so the OpenCode session stays stable. */
        default JSONObject sendSummaryRequest(
            TranslationConfig config,
            String body,
            String taskScope
        ) throws Exception {
            return sendSummaryRequest(config, body);
        }
    }

    private static final ProviderTransport REAL_TRANSPORT = new ProviderTransport() {
        @Override
        public void streamTranslationAttempt(
            TranslationConfig config,
            String body,
            StreamListener listener,
            int attemptNumber
        ) throws Exception {
            TranslationApiClient.streamTranslationAttemptReal(
                config,
                body,
                listener,
                attemptNumber,
                null,
                null
            );
        }

        @Override
        public void streamTranslationAttempt(
            TranslationConfig config,
            String body,
            StreamListener listener,
            int attemptNumber,
            AttemptHandle cancellation
        ) throws Exception {
            TranslationApiClient.streamTranslationAttemptReal(
                config,
                body,
                listener,
                attemptNumber,
                cancellation,
                null
            );
        }

        @Override
        public void streamTranslationAttempt(
            TranslationConfig config,
            String body,
            StreamListener listener,
            int attemptNumber,
            AttemptHandle cancellation,
            String taskScope
        ) throws Exception {
            TranslationApiClient.streamTranslationAttemptReal(
                config,
                body,
                listener,
                attemptNumber,
                cancellation,
                taskScope
            );
        }

        @Override
        public JSONObject sendSummaryRequest(
            TranslationConfig config,
            String body
        ) throws Exception {
            return TranslationApiClient.sendSummaryRequestReal(config, body, null);
        }

        @Override
        public JSONObject sendSummaryRequest(
            TranslationConfig config,
            String body,
            String taskScope
        ) throws Exception {
            return TranslationApiClient.sendSummaryRequestReal(config, body, taskScope);
        }
    };

    private static volatile ProviderTransport transport = REAL_TRANSPORT;

    /** Installs a fake transport for host tests; null restores the real one. */
    static void setTransportForTests(ProviderTransport replacement) {
        transport = replacement == null ? REAL_TRANSPORT : replacement;
    }

    public static final class IncompleteResponseException extends IOException {
        public IncompleteResponseException(String message) { super(message); }
    }

    public static final class GenerationStoppedException extends IllegalArgumentException {
        public final String reason;
        GenerationStoppedException(String reason) {
            super("provider generation stopped abnormally: " + reason);
            this.reason = reason;
        }
        public boolean isRefusal() {
            return "refusal".equals(reason) || "content_filter".equals(reason);
        }
    }

    public interface StreamListener {
        /** Continuations require the protocol end marker before exposing a complete story. */
        default boolean requiresStreamTerminator() { return false; }

        /** A network retry starts a fresh provider stream and NDJSON fragment. */
        void onAttemptStarted(int attemptNumber) throws Exception;

        void onTextDelta(String text) throws Exception;

        void onStreamCompleted(String stopReason) throws Exception;
    }

    /**
     * Provider-neutral handle for one in-flight HTTP attempt. The executor
     * only knows how to cancel this handle; protocol-specific connection
     * details stay inside this provider class.
     */
    public interface AttemptHandle {
        void cancel();

        boolean isCanceled();
    }

    private static final class HttpAttemptHandle implements AttemptHandle {
        private final AtomicBoolean canceled = new AtomicBoolean();
        /**
         * The connection and its owning worker form one binding identity.
         * Cancellation must re-check that identity while holding the same
         * monitor as detach; otherwise a delayed cancel can interrupt the
         * worker after it has already been reused for another request.
         */
        private final Object bindingLock = new Object();
        private Binding binding;

        private static final class Binding {
            private final HttpURLConnection connection;
            private final Thread ownerThread;

            private Binding(
                HttpURLConnection connection,
                Thread ownerThread
            ) {
                this.connection = connection;
                this.ownerThread = ownerThread;
            }
        }

        @Override
        public void cancel() {
            canceled.set(true);
            synchronized (bindingLock) {
                Binding active = binding;
                if (active == null) {
                    return;
                }
                try {
                    active.connection.disconnect();
                } catch (RuntimeException teardownFailure) {
                    // Cancellation is already durable at the JobStore seam;
                    // a transport teardown failure must not turn that
                    // accepted request into a Binder retryable error.
                    Log.w(
                        TAG,
                        "Could not disconnect canceled provider attempt",
                        teardownFailure
                    );
                }
                if (active.ownerThread != Thread.currentThread()) {
                    try {
                        // Keep the identity check and interrupt in one
                        // critical section. detach cannot publish a new
                        // binding (and the old worker cannot start its next
                        // attempt) until this call has completed.
                        if (binding == active) {
                            active.ownerThread.interrupt();
                        }
                    } catch (RuntimeException interruptFailure) {
                        Log.w(
                            TAG,
                            "Could not interrupt canceled provider attempt",
                            interruptFailure
                        );
                    }
                }
            }
        }

        @Override
        public boolean isCanceled() {
            return canceled.get();
        }

        private void attach(HttpURLConnection active) {
            synchronized (bindingLock) {
                binding = new Binding(active, Thread.currentThread());
                if (!canceled.get()) {
                    return;
                }
                try {
                    active.disconnect();
                } catch (RuntimeException teardownFailure) {
                    Log.w(
                        TAG,
                        "Could not disconnect provider attempt canceled "
                            + "before attach",
                        teardownFailure
                    );
                }
                Thread.currentThread().interrupt();
            }
        }

        private void detach(HttpURLConnection active) {
            synchronized (bindingLock) {
                if (binding != null
                    && binding.connection == active
                    && binding.ownerThread == Thread.currentThread()) {
                    binding = null;
                }
            }
        }
    }

    /** Creates a handle that can cancel the next/current provider attempt. */
    public static AttemptHandle newAttemptHandle() {
        return new HttpAttemptHandle();
    }

    /** A listener/decoder failure; never classify this as a network retry. */
    public static final class ListenerFailure extends Exception {
        private ListenerFailure(Throwable cause) {
            super("provider stream listener failed", cause);
        }
    }

    public static final class HttpStatusException extends IOException {
        private final int statusCode;
        private final String responseBody;

        HttpStatusException(int statusCode, String responseBody) {
            super("HTTP " + statusCode + ": " + truncate(responseBody, 4096));
            this.statusCode = statusCode;
            this.responseBody = responseBody;
        }

        public int getStatusCode() {
            return statusCode;
        }

        public String getResponseBody() {
            return responseBody;
        }
    }

    static final class ProviderStreamState {
        private boolean terminalEventSeen;
        private boolean streamTerminated;
        private String stopReason = "";
        private boolean sawText;
    }

    private TranslationApiClient() {
        throw new AssertionError("No instances");
    }

    public static List<String> listModels(
        String protocol,
        String configuredBaseUrl,
        String apiKey,
        String authStyle,
        Map<String, String> extraHeaders
    ) throws Exception {
        String normalizedProtocol = protocol == null
            ? ""
            : protocol.trim().toLowerCase(Locale.ROOT);
        if (!ProviderWire.isKnownProtocol(normalizedProtocol)) {
            throw new IllegalArgumentException(
                "unsupported API protocol: " + protocol
            );
        }

        String endpoint = resolveModelsEndpoint(
            normalizedProtocol,
            configuredBaseUrl == null ? "" : configuredBaseUrl
        );
        if ("anthropic".equals(normalizedProtocol)) {
            endpoint = appendQuery(endpoint, "limit=1000");
        }
        Set<String> modelIds = new LinkedHashSet<>();
        String pageToken = "";
        int pages = 0;
        do {
            if (++pages > MAX_MODEL_LIST_PAGES) {
                throw new IOException(
                    "provider returned more than " + MAX_MODEL_LIST_PAGES + " model-list pages"
                );
            }
            String pageEndpoint = pageToken.isEmpty()
                ? endpoint
                : modelListPageEndpoint(endpoint, pageToken);
            String responseBody = requestModelListPage(
                normalizedProtocol,
                pageEndpoint,
                apiKey,
                authStyle,
                extraHeaders
            );
            modelIds.addAll(ProviderWire.parseModelListPage(responseBody, normalizedProtocol));
            pageToken = ProviderWire.GOOGLE.equals(normalizedProtocol)
                ? ProviderWire.nextModelPageToken(responseBody)
                : "";
        } while (!pageToken.isEmpty());
        if (modelIds.isEmpty()) {
            throw new IllegalArgumentException(
                "model list response contains no model IDs"
            );
        }
        return new ArrayList<>(modelIds);
    }

    private static String requestModelListPage(
        String protocol,
        String endpoint,
        String apiKey,
        String authStyle,
        Map<String, String> extraHeaders
    ) throws Exception {
        HttpURLConnection connection = openConnection(endpoint);
        String key = apiKey == null ? "" : apiKey.trim();

        try {
            connection.setRequestMethod("GET");
            connection.setConnectTimeout(CONNECT_TIMEOUT_MS);
            connection.setReadTimeout(MODEL_READ_TIMEOUT_MS);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestProperty("Accept", "application/json");
            connection.setRequestProperty(
                "Content-Type",
                "application/json"
            );
            applyWireHeaders(
                connection,
                ProviderWire.modelListHeaders(
                    protocol,
                    key,
                    ProviderSession.userAgent(BuildConfig.VERSION_NAME),
                    authStyle,
                    extraHeaders
                )
            );

            int statusCode = connection.getResponseCode();
            InputStream responseStream = statusCode >= 400
                ? connection.getErrorStream()
                : connection.getInputStream();
            String responseBody;
            try (InputStream input = responseStream) {
                responseBody = input == null
                    ? ""
                    : IoUtils.readUtf8Limited(
                        input,
                        MAX_MODEL_RESPONSE_BYTES
                    );
            }
            if (statusCode < 200 || statusCode >= 300) {
                throw new IOException(
                    "HTTP "
                        + statusCode
                        + ": "
                        + truncate(redactSecret(responseBody, key), 4096)
                );
            }
            return responseBody;
        } finally {
            connection.disconnect();
        }
    }

    /**
     * Executes exactly one provider HTTP stream. Network retry ownership lives
     * in the request coordinator so that every attempt gets an isolated
     * decoder and result state.
     */
    public static void streamTranslationAttempt(
        TranslationConfig config,
        String body,
        StreamListener listener,
        int attemptNumber
    ) throws Exception {
        transport.streamTranslationAttempt(
            config,
            body,
            listener,
            attemptNumber
        );
    }

    /** Executes one stream while exposing only a provider-neutral cancel
     * handle to the Translation executor. */
    public static void streamTranslationAttempt(
        TranslationConfig config,
        String body,
        StreamListener listener,
        int attemptNumber,
        AttemptHandle cancellation
    ) throws Exception {
        streamTranslationAttempt(
            config,
            body,
            listener,
            attemptNumber,
            cancellation,
            null
        );
    }

    /** One generation attempt. {@code taskScope} keeps the OpenCode session stable across retries. */
    public static void streamTranslationAttempt(
        TranslationConfig config,
        String body,
        StreamListener listener,
        int attemptNumber,
        AttemptHandle cancellation,
        String taskScope
    ) throws Exception {
        transport.streamTranslationAttempt(
            config,
            body,
            listener,
            attemptNumber,
            cancellation,
            taskScope
        );
    }

    private static void streamTranslationAttemptReal(
        TranslationConfig config,
        String body,
        StreamListener listener,
        int attemptNumber,
        AttemptHandle cancellation,
        String taskScope
    ) throws Exception {
        if (config == null || body == null || listener == null) {
            throw new IllegalArgumentException(
                "config, body, and listener cannot be null"
            );
        }

        StreamTrace trace = new StreamTrace(config.shouldLogApiBodies());
        trace.log("start attempt=" + attemptNumber
            + " protocol=" + config.getProtocol() + " model=" + config.getModel()
            + " stream=" + config.isStreamingResponseEnabled());
        ScheduledFuture<?> waitLog = WAIT_LOGGER.scheduleAtFixedRate(
            () -> trace.log("waiting"),
            WAIT_LOG_INTERVAL_SECONDS,
            WAIT_LOG_INTERVAL_SECONDS,
            TimeUnit.SECONDS
        );
        try {
            if (cancellation != null && cancellation.isCanceled()) {
                throw new InterruptedException("provider attempt canceled");
            }
            try {
                listener.onAttemptStarted(attemptNumber);
            } catch (Exception e) {
                throw new ListenerFailure(e);
            }
            if (cancellation != null && cancellation.isCanceled()) {
                throw new InterruptedException("provider attempt canceled");
            }
            streamTranslationOnce(config, body, listener, cancellation, trace, taskScope);
            trace.stage("completed");
        } catch (Exception e) {
            // Exception messages may contain provider response bodies or URLs.
            trace.log("failed type=" + e.getClass().getSimpleName()
                + " canceled=" + (cancellation != null && cancellation.isCanceled()));
            throw e;
        } finally {
            waitLog.cancel(false);
            trace.log("ended");
        }
    }

    /**
     * Executes one non-streaming Summary Request and returns the parsed
     * provider response envelope. The caller owns retry and schema validation.
     */
    public static JSONObject sendSummaryRequest(
        TranslationConfig config,
        String body
    ) throws Exception {
        return sendSummaryRequest(config, body, null);
    }

    public static JSONObject sendSummaryRequest(
        TranslationConfig config,
        String body,
        String taskScope
    ) throws Exception {
        return transport.sendSummaryRequest(config, body, taskScope);
    }

    private static JSONObject sendSummaryRequestReal(
        TranslationConfig config,
        String body,
        String taskScope
    ) throws Exception {
        if (config == null || body == null) {
            throw new IllegalArgumentException(
                "config and body cannot be null"
            );
        }
        String endpoint = resolveSummaryEndpoint(config);
        HttpURLConnection connection = openConnection(endpoint);
        try {
            configureModelPost(connection);
            connection.setConnectTimeout(CONNECT_TIMEOUT_MS);
            connection.setReadTimeout(MODEL_READ_TIMEOUT_MS);
            connection.setInstanceFollowRedirects(false);
            connection.setDoOutput(true);
            connection.setRequestProperty("Accept", "application/json");
            connection.setRequestProperty(
                "Content-Type",
                "application/json; charset=utf-8"
            );
            applyWireHeaders(
                connection,
                generationHeaderMap(
                    config,
                    config.shouldSendThinkingParameters(),
                    endpoint,
                    taskScope
                )
            );

            byte[] requestBytes = body.getBytes(StandardCharsets.UTF_8);
            connection.setFixedLengthStreamingMode(requestBytes.length);
            try (OutputStream output = connection.getOutputStream()) {
                output.write(requestBytes);
                output.flush();
            }

            int statusCode = connection.getResponseCode();
            if (statusCode < 200 || statusCode >= 300) {
                InputStream errorStream = connection.getErrorStream();
                String errorBody;
                try (InputStream input = errorStream) {
                    errorBody = input == null
                        ? ""
                        : IoUtils.readUtf8Limited(
                            input,
                            MAX_ERROR_RESPONSE_BYTES
                        );
                }
                throw new HttpStatusException(
                    statusCode,
                    redactSecret(errorBody, config.getApiKey())
                );
            }

            String responseBody;
            try (InputStream input = connection.getInputStream()) {
                responseBody = IoUtils.readUtf8Limited(
                    input,
                    MAX_MODEL_RESPONSE_BYTES
                );
            }
            try {
                return new JSONObject(responseBody);
            } catch (org.json.JSONException e) {
                throw new IOException(
                    "summary response is not valid JSON",
                    e
                );
            }
        } finally {
            connection.disconnect();
        }
    }

    private static void streamTranslationOnce(
        TranslationConfig config,
        String body,
        StreamListener listener,
        AttemptHandle cancellation,
        StreamTrace trace,
        String taskScope
    ) throws Exception {
        trace.stage("opening_connection");
        String endpoint = resolveTranslationEndpoint(config);
        HttpURLConnection connection = openConnection(endpoint);
        // Do not log credentials, query parameters or arbitrary URL paths.
        trace.log("endpoint host=" + connection.getURL().getHost()
            + " chatCompletions=" + connection.getURL().getPath().endsWith("/chat/completions")
            + " messages=" + connection.getURL().getPath().endsWith("/messages"));
        HttpAttemptHandle concreteCancellation = cancellation
            instanceof HttpAttemptHandle
                ? (HttpAttemptHandle) cancellation
                : null;
        if (concreteCancellation != null) {
            concreteCancellation.attach(connection);
        }
        try {
            if (cancellation != null && cancellation.isCanceled()) {
                throw new InterruptedException("provider attempt canceled");
            }
            configureModelPost(connection);
            connection.setConnectTimeout(CONNECT_TIMEOUT_MS);
            // A non-streaming response may stay silent until generation finishes.
            // Zero disables the read timeout; cancellation still disconnects the request.
            connection.setReadTimeout(
                config.isStreamingResponseEnabled() ? TRANSLATION_READ_TIMEOUT_MS : 0
            );
            connection.setInstanceFollowRedirects(false);
            connection.setDoOutput(true);
            connection.setRequestProperty(
                "Accept",
                config.isStreamingResponseEnabled() ? "text/event-stream" : "application/json"
            );
            connection.setRequestProperty(
                "Content-Type",
                "application/json; charset=utf-8"
            );
            applyWireHeaders(
                connection,
                generationHeaderMap(
                    config,
                    config.shouldSendThinkingParameters(),
                    endpoint,
                    taskScope
                )
            );

            byte[] requestBytes = body.getBytes(StandardCharsets.UTF_8);
            connection.setFixedLengthStreamingMode(requestBytes.length);
            trace.log("requestBytes=" + requestBytes.length);
            trace.body("request", body, config.getApiKey());
            trace.stage("connecting_output");
            try (OutputStream output = connection.getOutputStream()) {
                trace.stage("writing_request");
                output.write(requestBytes);
                output.flush();
            }

            trace.stage("waiting_http_status");
            int statusCode = connection.getResponseCode();
            trace.log("httpStatus=" + statusCode);
            if (statusCode < 200 || statusCode >= 300) {
                trace.stage("reading_error_body");
                InputStream errorStream = connection.getErrorStream();
                String errorBody;
                try (InputStream input = errorStream) {
                    errorBody = input == null
                        ? ""
                        : IoUtils.readUtf8Limited(
                            input,
                            MAX_ERROR_RESPONSE_BYTES
                        );
                }
                trace.body("http_error", errorBody, config.getApiKey());
                throw new HttpStatusException(
                    statusCode,
                    redactSecret(errorBody, config.getApiKey())
                );
            }

            ProviderStreamState state = new ProviderStreamState();
            StreamListener tracedListener = new StreamListener() {
                @Override
                public boolean requiresStreamTerminator() { return listener.requiresStreamTerminator(); }

                @Override
                public void onAttemptStarted(int attemptNumber) throws Exception {
                    listener.onAttemptStarted(attemptNumber);
                }

                @Override
                public void onTextDelta(String text) throws Exception {
                    boolean first = trace.textChars == 0;
                    trace.textChars += text.length();
                    trace.phase = "text_callback";
                    if (first) {
                        trace.log("first_text");
                    }
                    listener.onTextDelta(text);
                    trace.phase = "dispatching_event";
                }

                @Override
                public void onStreamCompleted(String stopReason) throws Exception {
                    listener.onStreamCompleted(stopReason);
                }
            };
            if (!config.isStreamingResponseEnabled()) {
                trace.stage("reading_response_body");
                String responseBody;
                try (InputStream input = connection.getInputStream()) {
                    responseBody = IoUtils.readUtf8Limited(input, MAX_TRANSLATION_RESPONSE_BYTES);
                }
                trace.body("response", responseBody, config.getApiKey());
                trace.stage("parsing_response");
                dispatchCompleteResponse(config.getProtocol(), responseBody, tracedListener, state);
                trace.terminalSeen = state.terminalEventSeen;
                trace.log("response_received normalStop="
                    + isNormalStopReason(config.getProtocol(), state.stopReason));
            } else {
                trace.stage("reading_stream");
                try (InputStream input = connection.getInputStream();
                     BufferedReader reader = new BufferedReader(
                         new InputStreamReader(input, StandardCharsets.UTF_8)
                     )) {
                    readSse(
                        reader,
                        (eventName, data) -> {
                            trace.events++;
                            trace.phase = "dispatching_event";
                            if (trace.events == 1) {
                                trace.log("first_event");
                            }
                            if ("[DONE]".equals(data)) {
                                trace.log("done_marker");
                            }
                            dispatchProviderEvent(
                                config.getProtocol(), eventName, data, tracedListener, state
                            );
                            if (state.terminalEventSeen && !trace.terminalSeen) {
                                trace.terminalSeen = true;
                                trace.log("terminal_event normalStop="
                                    + isNormalStopReason(config.getProtocol(), state.stopReason));
                            }
                            trace.phase = "reading_stream";
                        },
                        trace,
                        config.getApiKey()
                    );
                    trace.stage("stream_eof");
                } catch (IOException e) {
                    if (listener.requiresStreamTerminator() && trace.events > 0
                        && !(e instanceof SocketTimeoutException)) {
                        throw new IncompleteResponseException("provider stream was interrupted before completion");
                    }
                    throw e;
                }
            }

            trace.stage("validating_stream");
            if (listener.requiresStreamTerminator()
                && ("refusal".equals(state.stopReason) || "content_filter".equals(state.stopReason))) {
                throw new GenerationStoppedException(state.stopReason);
            }
            if (!state.terminalEventSeen || (config.isStreamingResponseEnabled()
                && listener.requiresStreamTerminator() && !state.streamTerminated)) {
                throw new IncompleteResponseException(
                    "provider stream ended without a terminal event"
                );
            }
            if (!isNormalStopReason(
                    config.getProtocol(),
                    state.stopReason
                )) {
                throw new GenerationStoppedException(state.stopReason.isEmpty() ? "<missing>" : state.stopReason);
            }
            try {
                trace.stage("completion_callback");
                listener.onStreamCompleted(state.stopReason);
            } catch (Exception e) {
                throw new ListenerFailure(e);
            }
        } finally {
            if (concreteCancellation != null) {
                concreteCancellation.detach(connection);
            }
            connection.disconnect();
        }
    }

    private interface SseEventConsumer {
        void accept(String eventName, String data) throws Exception;
    }

    /** Feed non-streaming provider text through the same executor event decoder. */
    private static void dispatchCompleteResponse(
        String protocol,
        String responseBody,
        StreamListener listener,
        ProviderStreamState state
    ) throws Exception {
        if (ProviderWire.OPENAI_RESPONSES.equals(protocol)
            || ProviderWire.GOOGLE.equals(protocol)) {
            dispatchWireComplete(protocol, responseBody, listener, state);
            return;
        }
        JSONObject response = new JSONObject(responseBody);
        if (response.has("error")) {
            throw new IllegalArgumentException("provider returned an error response");
        }
        String text;
        if ("openai".equals(protocol)) {
            JSONObject choice = response.getJSONArray("choices").getJSONObject(0);
            JSONObject message = choice.getJSONObject("message");
            if (listener.requiresStreamTerminator() && message.opt("refusal") instanceof String
                && !message.getString("refusal").isEmpty()) {
                throw new GenerationStoppedException("refusal");
            }
            if (listener.requiresStreamTerminator() && "content_filter".equals(choice.optString("finish_reason"))) {
                throw new GenerationStoppedException("content_filter");
            }
            Object content = message.opt("content");
            if (!(content instanceof String)) {
                throw new IllegalArgumentException("provider response message.content must be a string");
            }
            text = (String) content;
            state.stopReason = choice.optString("finish_reason", "");
        } else {
            JSONArray blocks = response.getJSONArray("content");
            StringBuilder content = new StringBuilder();
            for (int index = 0; index < blocks.length(); index++) {
                JSONObject block = blocks.getJSONObject(index);
                if ("text".equals(block.optString("type", ""))) {
                    Object value = block.opt("text");
                    if (!(value instanceof String)) {
                        throw new IllegalArgumentException("provider text block must contain a string");
                    }
                    content.append((String) value);
                }
            }
            text = content.toString();
            state.stopReason = response.optString("stop_reason", "");
        }
        state.terminalEventSeen = !state.stopReason.isEmpty();
        if (!text.isEmpty()) {
            try {
                listener.onTextDelta(text);
            } catch (Exception e) {
                throw new ListenerFailure(e);
            }
        }
    }

    private static void readSse(
        BufferedReader reader,
        SseEventConsumer consumer,
        StreamTrace trace,
        String apiKey
    ) throws Exception {
        String eventName = "";
        StringBuilder data = new StringBuilder();
        String line;
        while ((line = reader.readLine()) != null) {
            trace.lines++;
            trace.lastLineAt = SystemClock.elapsedRealtime();
            // Capture before parsing/listener callbacks, including thinking,
            // heartbeat lines, terminal markers and malformed provider events.
            trace.body("sse_line", line, apiKey);
            if (trace.lines == 1) {
                trace.log("first_line");
            }
            if (line.isEmpty()) {
                if (data.length() > 0) {
                    consumer.accept(eventName, data.toString());
                }
                eventName = "";
                data.setLength(0);
                continue;
            }
            if (line.startsWith(":")) {
                continue;
            }
            if (line.startsWith("event:")) {
                eventName = line.substring("event:".length()).trim();
            } else if (line.startsWith("data:")) {
                if (data.length() > 0) {
                    data.append('\n');
                }
                data.append(line.substring("data:".length()).trim());
            }
        }
        if (data.length() > 0) {
            consumer.accept(eventName, data.toString());
        }
    }

    static void dispatchProviderEvent(
        String protocol,
        String eventName,
        String data,
        StreamListener listener,
        ProviderStreamState state
    ) throws Exception {
        if (ProviderWire.OPENAI_RESPONSES.equals(protocol)
            || ProviderWire.GOOGLE.equals(protocol)) {
            dispatchWireEvent(protocol, eventName, data, listener, state);
            return;
        }
        if ("openai".equals(protocol)) {
            dispatchOpenAiEvent(data, listener, state);
        } else {
            dispatchAnthropicEvent(eventName, data, listener, state);
        }
    }

    private static void dispatchWireComplete(
        String protocol,
        String responseBody,
        StreamListener listener,
        ProviderStreamState state
    ) throws Exception {
        ProviderWire.ParsedText parsed;
        try {
            parsed = ProviderWire.parseComplete(
                protocol,
                new JSONObject(responseBody),
                listener.requiresStreamTerminator()
            );
        } catch (ProviderWire.AbnormalStop stop) {
            throw new GenerationStoppedException(stop.reason);
        }
        state.stopReason = parsed.stopReason;
        state.terminalEventSeen = true;
        state.streamTerminated = true;
        if (!parsed.text.isEmpty()) {
            try {
                listener.onTextDelta(parsed.text);
            } catch (Exception e) {
                throw new ListenerFailure(e);
            }
        }
    }

    private static void dispatchWireEvent(
        String protocol,
        String eventName,
        String data,
        StreamListener listener,
        ProviderStreamState state
    ) throws Exception {
        ProviderWire.StreamProgress progress = new ProviderWire.StreamProgress();
        progress.stopReason = state.stopReason;
        progress.terminalEventSeen = state.terminalEventSeen;
        progress.streamTerminated = state.streamTerminated;
        progress.sawText = state.sawText;
        String text;
        try {
            text = ProviderWire.parseStreamEvent(
                protocol,
                eventName,
                data,
                progress,
                listener.requiresStreamTerminator()
            );
        } catch (ProviderWire.AbnormalStop stop) {
            throw new GenerationStoppedException(stop.reason);
        }
        state.stopReason = progress.stopReason;
        state.terminalEventSeen = progress.terminalEventSeen;
        state.streamTerminated = progress.streamTerminated;
        state.sawText = progress.sawText;
        if (!text.isEmpty()) {
            try {
                listener.onTextDelta(text);
            } catch (Exception e) {
                throw new ListenerFailure(e);
            }
        }
    }

    private static void dispatchOpenAiEvent(
        String data,
        StreamListener listener,
        ProviderStreamState state
    ) throws Exception {
        if ("[DONE]".equals(data)) {
            state.streamTerminated = true;
            state.terminalEventSeen = true;
            return;
        }

        JSONObject event = new JSONObject(data);
        JSONObject error = event.optJSONObject("error");
        if (error != null) {
            throw new IllegalArgumentException(
                "provider stream error: "
                    + error.optString("message", error.toString())
            );
        }
        JSONArray choices = event.optJSONArray("choices");
        if (choices == null || choices.length() == 0) {
            return;
        }
        JSONObject choice = choices.optJSONObject(0);
        if (choice == null) {
            return;
        }
        JSONObject delta = choice.optJSONObject("delta");
        if (delta != null) {
            if (listener.requiresStreamTerminator() && delta.opt("refusal") instanceof String
                && !delta.getString("refusal").isEmpty()) {
                throw new GenerationStoppedException("refusal");
            }
            Object content = delta.opt("content");
            if (content instanceof String && !((String) content).isEmpty()) {
                try {
                    listener.onTextDelta((String) content);
                } catch (Exception e) {
                    throw new ListenerFailure(e);
                }
            }
        }
        Object finishValue = choice.opt("finish_reason");
        if (finishValue instanceof String) {
            state.stopReason = (String) finishValue;
            if (!state.stopReason.isEmpty()) {
                state.terminalEventSeen = true;
            }
        }
    }

    private static void dispatchAnthropicEvent(
        String eventName,
        String data,
        StreamListener listener,
        ProviderStreamState state
    ) throws Exception {
        JSONObject event = new JSONObject(data);
        String type = event.optString("type", eventName);
        if ("error".equals(type)) {
            JSONObject error = event.optJSONObject("error");
            throw new IllegalArgumentException(
                "provider stream error: "
                    + (
                        error == null
                            ? event.toString()
                            : error.optString("message", error.toString())
                    )
            );
        }
        if ("content_block_delta".equals(type)) {
            JSONObject delta = event.optJSONObject("delta");
            if (delta != null && "text_delta".equals(
                    delta.optString("type", "")
                )) {
                String text = delta.optString("text", "");
                if (!text.isEmpty()) {
                    try {
                        listener.onTextDelta(text);
                    } catch (Exception e) {
                        throw new ListenerFailure(e);
                    }
                }
            }
            return;
        }
        if ("message_delta".equals(type)) {
            JSONObject delta = event.optJSONObject("delta");
            if (delta != null) {
                state.stopReason = delta.optString(
                    "stop_reason",
                    state.stopReason
                );
            }
            return;
        }
        if ("message_stop".equals(type)) {
            state.streamTerminated = true;
            state.terminalEventSeen = true;
        }
    }

    private static boolean isNormalStopReason(
        String protocol,
        String stopReason
    ) {
        return ProviderWire.isNormalStop(protocol, stopReason);
    }

    static String resolveModelsEndpoint(
        String protocol,
        String configuredBaseUrl
    ) {
        return ProviderWire.resolveModelsEndpoint(protocol, configuredBaseUrl);
    }

    static String resolveTranslationEndpoint(TranslationConfig config) {
        return ProviderWire.resolveGenerationEndpoint(
            config.getProtocol(),
            config.getRequestBaseUrl(),
            config.getModel(),
            config.isStreamingResponseEnabled()
        );
    }

    /** Summaries always read one JSON body, even when translation streaming is on. */
    static String resolveSummaryEndpoint(TranslationConfig config) {
        return ProviderWire.resolveGenerationEndpoint(
            config.getProtocol(),
            config.getRequestBaseUrl(),
            config.getModel(),
            false
        );
    }

    static Map<String, String> generationHeaderMap(
        TranslationConfig config,
        boolean anthropicThinkingBeta,
        String endpoint,
        String taskScope
    ) {
        Map<String, String> headers = ProviderWire.generationHeaders(
            config.getProtocol(),
            config.getApiKey(),
            ProviderSession.userAgent(BuildConfig.VERSION_NAME),
            anthropicThinkingBeta,
            config.getAuthStyle(),
            config.getExtraHeaders()
        );
        String session = ProviderSession.sessionHeader(
            ProviderSession.KIND_GENERATION,
            endpoint,
            taskScope
        );
        if (session != null) {
            headers.put(ProviderSession.HEADER, session);
        } else if (ProviderSession.isCommandCodeEndpoint(endpoint)
            && taskScope != null && !taskScope.isEmpty()) {
            headers.put(
                ProviderSession.COMMAND_CODE_HEADER,
                ProviderSession.idFor(taskScope)
            );
        }
        return headers;
    }

    private static void applyWireHeaders(
        HttpURLConnection connection,
        Map<String, String> headers
    ) {
        for (Map.Entry<String, String> entry : headers.entrySet()) {
            connection.setRequestProperty(entry.getKey(), entry.getValue());
        }
    }

    private static HttpURLConnection openConnection(String endpoint)
        throws Exception {
        URI uri = new URI(endpoint);
        String scheme = uri.getScheme();
        if (!"https".equalsIgnoreCase(scheme)
            && !"http".equalsIgnoreCase(scheme)) {
            throw new IllegalArgumentException(
                "API URL must use http or https"
            );
        }
        return (HttpURLConnection) uri.toURL().openConnection();
    }

    private static void configureModelPost(HttpURLConnection connection) throws ProtocolException {
        connection.setRequestMethod("POST");
        // The native client has no referring web page.
        connection.setRequestProperty("Origin", "null");
        connection.setRequestProperty("Referer", "about:blank");
    }

    public static boolean isRetryableNetworkException(Throwable error) {
        Throwable current = error;
        while (current != null) {
            if (current instanceof IOException
                || current instanceof SocketTimeoutException
                || current instanceof SocketException
                || current instanceof UnknownHostException) {
                return true;
            }
            current = current.getCause();
        }
        return false;
    }

    public static boolean isRetryableHttpStatus(int statusCode) {
        return statusCode == 408
            || statusCode == 429
            || (statusCode >= 500 && statusCode <= 599);
    }

    public static void waitBeforeRetry(int retryNumber)
        throws InterruptedException {
        int exponent = Math.min(Math.max(retryNumber - 1, 0), 3);
        long delayMs = Math.min(
            RETRY_BASE_DELAY_MS * (1L << exponent),
            RETRY_MAX_DELAY_MS
        );
        try {
            Thread.sleep(delayMs);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw e;
        }
    }

    public static void logNetworkRetry(
        String reason,
        int retry,
        int maxRetries
    ) {
        Log.w(
            TAG,
            "Retrying translation stream after "
                + reason
                + " (retry "
                + retry
                + "/"
                + maxRetries
                + ")"
        );
    }

    private static String appendQuery(String url, String query) {
        return url + (url.contains("?") ? "&" : "?") + query;
    }

    static String modelListPageEndpoint(String endpoint, String pageToken) {
        return appendQuery(endpoint, "pageToken=" + encodeQueryValue(pageToken));
    }

    private static String encodeQueryValue(String value) {
        try {
            return URLEncoder.encode(value, "UTF-8").replace("+", "%20");
        } catch (UnsupportedEncodingException impossible) {
            throw new IllegalStateException("UTF-8 is unavailable", impossible);
        }
    }

    private static String formatElapsed(long elapsedMs) {
        long totalSeconds = Math.max(0L, elapsedMs) / 1_000L;
        long minutes = totalSeconds / 60L;
        long seconds = totalSeconds % 60L;
        return minutes + "m" + seconds + "s";
    }

    private static String redactSecret(String value, String secret) {
        if (value == null || secret == null || secret.isEmpty()) {
            return value == null ? "" : value;
        }
        return value.replace(secret, "[REDACTED]");
    }

    private static String safeMessage(Throwable error) {
        String message = error.getMessage();
        return message == null || message.trim().isEmpty()
            ? error.getClass().getSimpleName()
            : message;
    }

    private static String truncate(String value, int maxLength) {
        if (value == null) {
            return "";
        }
        return value.length() <= maxLength
            ? value
            : value.substring(0, maxLength);
    }
}
