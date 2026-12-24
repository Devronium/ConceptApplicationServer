//------------ standard header -----------------------------------//
#include "stdlibrary.h"
//------------ end of standard header ----------------------------//
#include "library.h"
#include "pointer_list.h"

#include <stdint.h>
#include <memory>
#include <string>
#include <vector>

#include <sherpa-onnx/c-api/c-api.h>

// silence appended after the speech, so that streaming models emit the last words
#define TAIL_PADDING_MS     1000

DEFINE_LIST(sherpa_asr);
DEFINE_LIST(sherpa_stream);
DEFINE_LIST(sherpa_tts);

struct SherpaAsr {
    const SherpaOnnxOfflineRecognizer *offline = NULL;
    const SherpaOnnxOnlineRecognizer  *online  = NULL;
    std::string language;
    // silence added before the speech (some models miss or drop the first words without it);
    // non-streaming models get it after the speech too
    int padding_ms = 1000;

    ~SherpaAsr() {
        if (offline)
            SherpaOnnxDestroyOfflineRecognizer(offline);
        if (online)
            SherpaOnnxDestroyOnlineRecognizer(online);
    }
};

typedef std::shared_ptr<SherpaAsr> SherpaAsrRef;

typedef std::shared_ptr<const SherpaOnnxOfflineTts> SherpaTtsRef;

// A model published to the other workers. It isn't kept in a list: its address is
// given to the script as a number. The tag catches an ASR address used for TTS
// (or the other way around). It can't protect against an arbitrary number.
#define SHARED_ASR_TAG      0x53415352
#define SHARED_TTS_TAG      0x53545453

template <class T> struct SherpaShared {
    uint32_t tag;
    T model;
};

// live stream, only for streaming models. It keeps its recognizer alive.
struct SherpaStream {
    SherpaAsrRef asr;
    const SherpaOnnxOnlineStream *stream = NULL;
    int sample_rate = 16000;

    void Open();

    void Close() {
        if (stream)
            SherpaOnnxDestroyOnlineStream(stream);
        stream = NULL;
    }

    ~SherpaStream() {
        Close();
    }
};
//=====================================================================================//
static std::vector<float> Silence(int sample_rate, int ms) {
    return std::vector<float>((size_t)sample_rate * ms / 1000, 0.0f);
}
//=====================================================================================//
// appends 16 bit mono PCM (a Concept string buffer) as float samples
static void AddPCM(std::vector<float> &out, const char *buffer, long len) {
    const int16_t *pcm = (const int16_t *)buffer;
    long samples = len / 2;
    out.reserve(out.size() + samples);
    for (long i = 0; i < samples; i ++)
        out.push_back(pcm[i] / 32768.0f);
}
//=====================================================================================//
static void Feed(const SherpaOnnxOnlineStream *stream, int sample_rate, const std::vector<float> &samples) {
    if (samples.size())
        SherpaOnnxOnlineStreamAcceptWaveform(stream, sample_rate, samples.data(), (int32_t)samples.size());
}
//=====================================================================================//
static std::string DecodeOnline(const SherpaOnnxOnlineRecognizer *recognizer, const SherpaOnnxOnlineStream *stream) {
    while (SherpaOnnxIsOnlineStreamReady(recognizer, stream))
        SherpaOnnxDecodeOnlineStream(recognizer, stream);

    std::string text;
    const SherpaOnnxOnlineRecognizerResult *result = SherpaOnnxGetOnlineStreamResult(recognizer, stream);
    if (result) {
        if (result->text)
            text = result->text;
        SherpaOnnxDestroyOnlineRecognizerResult(result);
    }
    return text;
}
//=====================================================================================//
void SherpaStream::Open() {
    Close();
    stream = SherpaOnnxCreateOnlineStream(asr->online);
    if (!stream)
        return;
    if (asr->language.size())
        SherpaOnnxOnlineStreamSetOption(stream, "language", asr->language.c_str());
    Feed(stream, sample_rate, Silence(sample_rate, asr->padding_ms));
}
//=====================================================================================//
// option readers for associative arrays
static int HasOption(void *arr, INVOKE_CALL Invoke, const char *key) {
    return Invoke(INVOKE_ARRAY_ELEMENT_IS_SET, arr, (INTEGER)-1, key) == 1;
}

static std::string StringOption(void *arr, INVOKE_CALL Invoke, const char *key, const char *default_value = "") {
    if (HasOption(arr, Invoke, key)) {
        INTEGER type = 0;
        char    *str = NULL;
        NUMBER  nr   = 0;
        Invoke(INVOKE_GET_ARRAY_ELEMENT_BY_KEY, arr, key, &type, &str, &nr);
        if ((type == VARIABLE_STRING) && (str))
            return std::string(str);
    }
    return std::string(default_value);
}

static NUMBER NumberOption(void *arr, INVOKE_CALL Invoke, const char *key, NUMBER default_value) {
    if (HasOption(arr, Invoke, key)) {
        INTEGER type = 0;
        char    *str = NULL;
        NUMBER  nr   = 0;
        Invoke(INVOKE_GET_ARRAY_ELEMENT_BY_KEY, arr, key, &type, &str, &nr);
        if (type == VARIABLE_NUMBER)
            return nr;
    }
    return default_value;
}
//=====================================================================================//
CONCEPT_DLL_API ON_CREATE_CONTEXT MANAGEMENT_PARAMETERS {
    INIT_LIST(sherpa_asr);
    INIT_LIST(sherpa_stream);
    INIT_LIST(sherpa_tts);
    return 0;
}
//=====================================================================================//
CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS {
    if (!HANDLER) {
        DEINIT_LIST(sherpa_asr);
        DEINIT_LIST(sherpa_stream);
        DEINIT_LIST(sherpa_tts);
    }
    return 0;
}
//=====================================================================================//
// SherpaASRCreate(options) -> handle, or 0 on error
//   transducer (Parakeet): encoder, decoder, joiner, tokens
//   Whisper              : encoder, decoder, tokens, language
//   NeMo CTC             : model, tokens
//   streaming transducer : encoder, decoder, joiner, tokens, streaming=1, language
//   optional             : threads=1, provider="cpu", model_type, padding_ms=1000
CONCEPT_FUNCTION_IMPL(SherpaASRCreate, 1)
    T_ARRAY(SherpaASRCreate, 0)

    void *options = PARAMETER(0);

    std::string encoder    = StringOption(options, Invoke, "encoder");
    std::string decoder    = StringOption(options, Invoke, "decoder");
    std::string joiner     = StringOption(options, Invoke, "joiner");
    std::string model      = StringOption(options, Invoke, "model");
    std::string tokens     = StringOption(options, Invoke, "tokens");
    std::string provider   = StringOption(options, Invoke, "provider", "cpu");
    std::string model_type = StringOption(options, Invoke, "model_type");
    int threads            = (int)NumberOption(options, Invoke, "threads", 1);

    SherpaAsrRef asr = std::make_shared<SherpaAsr>();
    asr->language    = StringOption(options, Invoke, "language");
    asr->padding_ms  = (int)NumberOption(options, Invoke, "padding_ms", 1000);
    if (asr->padding_ms < 0)
        asr->padding_ms = 0;

    try {
        if (NumberOption(options, Invoke, "streaming", 0)) {
            SherpaOnnxOnlineRecognizerConfig config = {};
            config.model_config.transducer.encoder = encoder.c_str();
            config.model_config.transducer.decoder = decoder.c_str();
            config.model_config.transducer.joiner  = joiner.c_str();
            config.model_config.tokens             = tokens.c_str();
            config.model_config.num_threads        = threads;
            config.model_config.provider           = provider.c_str();
            config.model_config.model_type         = model_type.c_str();

            asr->online = SherpaOnnxCreateOnlineRecognizer(&config);
        } else {
            SherpaOnnxOfflineRecognizerConfig config = {};
            if (model.size()) {
                config.model_config.nemo_ctc.model = model.c_str();
            } else
            if (joiner.size()) {
                config.model_config.transducer.encoder = encoder.c_str();
                config.model_config.transducer.decoder = decoder.c_str();
                config.model_config.transducer.joiner  = joiner.c_str();
            } else {
                config.model_config.whisper.encoder  = encoder.c_str();
                config.model_config.whisper.decoder  = decoder.c_str();
                config.model_config.whisper.language = asr->language.c_str();
                config.model_config.whisper.task     = "transcribe";
            }
            config.model_config.tokens      = tokens.c_str();
            config.model_config.num_threads = threads;
            config.model_config.provider    = provider.c_str();
            config.model_config.model_type  = model_type.c_str();

            asr->offline = SherpaOnnxCreateOfflineRecognizer(&config);
        }
    } catch (...) {
        RETURN_NUMBER(0);
        return 0;
    }

    if ((!asr->online) && (!asr->offline)) {
        RETURN_NUMBER(0);
        return 0;
    }

    SherpaAsrRef *handle = new SherpaAsrRef(asr);
    RETURN_NUMBER(MAP_POINTER(sherpa_asr, handle, PARAMETERS->HANDLER));
END_IMPL
//=====================================================================================//
CONCEPT_FUNCTION_IMPL(SherpaASRIsStreaming, 1)
    T_HANDLE(SherpaASRIsStreaming, 0)

    SherpaAsrRef *asr = (SherpaAsrRef *)GET_POINTER(sherpa_asr, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!asr)
        return (void *)"SherpaASRIsStreaming: invalid handle";

    RETURN_NUMBER((*asr)->online ? 1 : 0);
END_IMPL
//=====================================================================================//
// SherpaASR(handle, pcm16_buffer [, sample_rate = 16000]) -> text of the whole buffer
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(SherpaASR, 2, 3)
    T_HANDLE(SherpaASR, 0)
    T_STRING(SherpaASR, 1)

    int sample_rate = 16000;
    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(SherpaASR, 2)
        sample_rate = PARAM_INT(2);
    }
    if (sample_rate <= 0)
        return (void *)"SherpaASR: invalid sample rate";

    SherpaAsrRef *handle = (SherpaAsrRef *)GET_POINTER(sherpa_asr, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!handle)
        return (void *)"SherpaASR: invalid handle";

    if (PARAM_LEN(1) < 2) {
        RETURN_STRING("");
        return 0;
    }

    SherpaAsrRef asr = *handle;
    std::string text;
    try {
        std::vector<float> samples = Silence(sample_rate, asr->padding_ms);
        AddPCM(samples, PARAM(1), PARAM_LEN(1));

        if (asr->online) {
            SherpaStream stream;
            stream.asr         = asr;
            stream.sample_rate = sample_rate;
            stream.Open();
            if (stream.stream) {
                // Open() already added the leading silence
                samples.erase(samples.begin(), samples.begin() + Silence(sample_rate, asr->padding_ms).size());
                Feed(stream.stream, sample_rate, samples);
                Feed(stream.stream, sample_rate, Silence(sample_rate, TAIL_PADDING_MS));
                SherpaOnnxOnlineStreamInputFinished(stream.stream);
                text = DecodeOnline(asr->online, stream.stream);
            }
        } else {
            const SherpaOnnxOfflineStream *stream = SherpaOnnxCreateOfflineStream(asr->offline);
            if (stream) {
                // silence after the speech too: short phrases can come back empty without it
                samples.resize(samples.size() + Silence(sample_rate, asr->padding_ms).size(), 0.0f);
                SherpaOnnxAcceptWaveformOffline(stream, sample_rate, samples.data(), (int32_t)samples.size());
                SherpaOnnxDecodeOfflineStream(asr->offline, stream);
                const SherpaOnnxOfflineRecognizerResult *result = SherpaOnnxGetOfflineStreamResult(stream);
                if (result) {
                    if (result->text)
                        text = result->text;
                    SherpaOnnxDestroyOfflineRecognizerResult(result);
                }
                SherpaOnnxDestroyOfflineStream(stream);
            }
        }
    } catch (...) {
        return (void *)"SherpaASR: decoding failed";
    }
    RETURN_STRING(text.c_str());
END_IMPL
//=====================================================================================//
CONCEPT_FUNCTION_IMPL(SherpaASRDone, 1)
    T_NUMBER(SherpaASRDone, 0)

    SherpaAsrRef *asr = (SherpaAsrRef *)FREE_POINTER(sherpa_asr, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (asr)
        delete asr;

    SET_NUMBER(0, 0);
    RETURN_NUMBER(0);
END_IMPL
//=====================================================================================//
// SherpaStreamCreate(asr_handle [, sample_rate = 16000]) -> stream handle
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(SherpaStreamCreate, 1, 2)
    T_HANDLE(SherpaStreamCreate, 0)

    int sample_rate = 16000;
    if (PARAMETERS_COUNT > 1) {
        T_NUMBER(SherpaStreamCreate, 1)
        sample_rate = PARAM_INT(1);
    }

    SherpaAsrRef *asr = (SherpaAsrRef *)GET_POINTER(sherpa_asr, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if ((!asr) || (!(*asr)->online))
        return (void *)"SherpaStreamCreate: a streaming recognizer is required";
    if (sample_rate <= 0)
        return (void *)"SherpaStreamCreate: invalid sample rate";

    SherpaStream *stream = new SherpaStream();
    stream->asr         = *asr;
    stream->sample_rate = sample_rate;
    stream->Open();
    if (!stream->stream) {
        delete stream;
        RETURN_NUMBER(0);
        return 0;
    }
    RETURN_NUMBER(MAP_POINTER(sherpa_stream, stream, PARAMETERS->HANDLER));
END_IMPL
//=====================================================================================//
// SherpaStreamAdd(stream, pcm16_buffer) -> partial text
CONCEPT_FUNCTION_IMPL(SherpaStreamAdd, 2)
    T_HANDLE(SherpaStreamAdd, 0)
    T_STRING(SherpaStreamAdd, 1)

    SherpaStream *stream = (SherpaStream *)GET_POINTER(sherpa_stream, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if ((!stream) || (!stream->stream))
        return (void *)"SherpaStreamAdd: invalid handle";

    std::string text;
    try {
        std::vector<float> samples;
        AddPCM(samples, PARAM(1), PARAM_LEN(1));
        Feed(stream->stream, stream->sample_rate, samples);
        text = DecodeOnline(stream->asr->online, stream->stream);
    } catch (...) {
        return (void *)"SherpaStreamAdd: decoding failed";
    }
    RETURN_STRING(text.c_str());
END_IMPL
//=====================================================================================//
// SherpaStreamFinish(stream) -> final text. The stream is then ready for the next utterance.
CONCEPT_FUNCTION_IMPL(SherpaStreamFinish, 1)
    T_HANDLE(SherpaStreamFinish, 0)

    SherpaStream *stream = (SherpaStream *)GET_POINTER(sherpa_stream, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if ((!stream) || (!stream->stream))
        return (void *)"SherpaStreamFinish: invalid handle";

    std::string text;
    try {
        Feed(stream->stream, stream->sample_rate, Silence(stream->sample_rate, TAIL_PADDING_MS));
        SherpaOnnxOnlineStreamInputFinished(stream->stream);
        text = DecodeOnline(stream->asr->online, stream->stream);
        stream->Open();
    } catch (...) {
        return (void *)"SherpaStreamFinish: decoding failed";
    }
    RETURN_STRING(text.c_str());
END_IMPL
//=====================================================================================//
CONCEPT_FUNCTION_IMPL(SherpaStreamDone, 1)
    T_NUMBER(SherpaStreamDone, 0)

    SherpaStream *stream = (SherpaStream *)FREE_POINTER(sherpa_stream, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (stream)
        delete stream;

    SET_NUMBER(0, 0);
    RETURN_NUMBER(0);
END_IMPL
//=====================================================================================//
// SherpaTTSCreate(options) -> handle, or 0 on error
//   VITS / Piper: model, tokens, data_dir (espeak-ng-data), lexicon
//   Kokoro      : model, voices, tokens, data_dir, lexicon, language
//   optional    : threads=1, provider="cpu"
CONCEPT_FUNCTION_IMPL(SherpaTTSCreate, 1)
    T_ARRAY(SherpaTTSCreate, 0)

    void *options = PARAMETER(0);

    std::string model    = StringOption(options, Invoke, "model");
    std::string tokens   = StringOption(options, Invoke, "tokens");
    std::string data_dir = StringOption(options, Invoke, "data_dir");
    std::string lexicon  = StringOption(options, Invoke, "lexicon");
    std::string voices   = StringOption(options, Invoke, "voices");
    std::string language = StringOption(options, Invoke, "language");
    std::string provider = StringOption(options, Invoke, "provider", "cpu");

    SherpaOnnxOfflineTtsConfig config = {};
    if (voices.size()) {
        config.model.kokoro.model    = model.c_str();
        config.model.kokoro.voices   = voices.c_str();
        config.model.kokoro.tokens   = tokens.c_str();
        config.model.kokoro.data_dir = data_dir.c_str();
        config.model.kokoro.lexicon  = lexicon.c_str();
        config.model.kokoro.lang     = language.c_str();
    } else {
        config.model.vits.model    = model.c_str();
        config.model.vits.tokens   = tokens.c_str();
        config.model.vits.data_dir = data_dir.c_str();
        config.model.vits.lexicon  = lexicon.c_str();
    }
    config.model.num_threads = (int)NumberOption(options, Invoke, "threads", 1);
    config.model.provider    = provider.c_str();

    const SherpaOnnxOfflineTts *tts = NULL;
    try {
        tts = SherpaOnnxCreateOfflineTts(&config);
    } catch (...) {
        tts = NULL;
    }
    if (!tts) {
        RETURN_NUMBER(0);
        return 0;
    }
    SherpaTtsRef *handle = new SherpaTtsRef(tts, SherpaOnnxDestroyOfflineTts);
    RETURN_NUMBER(MAP_POINTER(sherpa_tts, handle, PARAMETERS->HANDLER));
END_IMPL
//=====================================================================================//
CONCEPT_FUNCTION_IMPL(SherpaTTSSampleRate, 1)
    T_HANDLE(SherpaTTSSampleRate, 0)

    SherpaTtsRef *handle = (SherpaTtsRef *)GET_POINTER(sherpa_tts, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!handle)
        return (void *)"SherpaTTSSampleRate: invalid handle";
    const SherpaOnnxOfflineTts *tts = handle->get();

    RETURN_NUMBER(SherpaOnnxOfflineTtsSampleRate(tts));
END_IMPL
//=====================================================================================//
// SherpaTTS(handle, text [, speaker = 0, speed = 1, sample_rate = model rate]) -> 16 bit mono PCM
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(SherpaTTS, 2, 5)
    T_HANDLE(SherpaTTS, 0)
    T_STRING(SherpaTTS, 1)

    int speaker     = 0;
    float speed     = 1.0f;
    int sample_rate = 0;

    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(SherpaTTS, 2)
        speaker = PARAM_INT(2);
    }
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(SherpaTTS, 3)
        if (PARAM(3) > 0)
            speed = (float)PARAM(3);
    }
    if (PARAMETERS_COUNT > 4) {
        T_NUMBER(SherpaTTS, 4)
        sample_rate = PARAM_INT(4);
    }

    SherpaTtsRef *handle = (SherpaTtsRef *)GET_POINTER(sherpa_tts, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!handle)
        return (void *)"SherpaTTS: invalid handle";
    const SherpaOnnxOfflineTts *tts = handle->get();

    if (!PARAM_LEN(1)) {
        RETURN_STRING("");
        return 0;
    }

    const SherpaOnnxGeneratedAudio *audio = NULL;
    try {
        SherpaOnnxGenerationConfig config;
        memset(&config, 0, sizeof(config));
        config.sid           = speaker;
        config.speed         = speed;
        config.silence_scale = 0.2f;
        audio = SherpaOnnxOfflineTtsGenerateWithConfig(tts, PARAM(1), &config, NULL, NULL);
    } catch (...) {
        audio = NULL;
    }
    if ((!audio) || (audio->n <= 0)) {
        if (audio)
            SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
        RETURN_STRING("");
        return 0;
    }

    const float *samples = audio->samples;
    int32_t count        = audio->n;

    const SherpaOnnxLinearResampler *resampler = NULL;
    const SherpaOnnxResampleOut *resampled     = NULL;
    if ((sample_rate > 0) && (sample_rate != audio->sample_rate)) {
        int32_t lowest = sample_rate < audio->sample_rate ? sample_rate : audio->sample_rate;
        resampler = SherpaOnnxCreateLinearResampler(audio->sample_rate, sample_rate, 0.99f * 0.5f * lowest, 6);
        if (resampler)
            resampled = SherpaOnnxLinearResamplerResample(resampler, samples, count, 1);
        if (resampled) {
            samples = resampled->samples;
            count   = resampled->n;
        } else
            count = 0;
    }

    // Concept string buffer, handed over to the interpreter without another copy
    char *output = NULL;
    if (count > 0)
        CORE_NEW((size_t)count * 2 + 1, output);

    if (output) {
        int16_t *pcm = (int16_t *)output;
        for (int32_t i = 0; i < count; i ++) {
            float sample = samples[i];
            if (sample > 1.0f)
                sample = 1.0f;
            else
            if (sample < -1.0f)
                sample = -1.0f;
            pcm[i] = (int16_t)(sample * 32767);
        }
        output[(size_t)count * 2] = 0;
        SetVariable(RESULT, -1, output, (NUMBER)count * 2);
    } else {
        RETURN_STRING("");
    }

    if (resampled)
        SherpaOnnxLinearResamplerResampleFree(resampled);
    if (resampler)
        SherpaOnnxDestroyLinearResampler(resampler);
    SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
END_IMPL
//=====================================================================================//
CONCEPT_FUNCTION_IMPL(SherpaTTSDone, 1)
    T_NUMBER(SherpaTTSDone, 0)

    SherpaTtsRef *tts = (SherpaTtsRef *)FREE_POINTER(sherpa_tts, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (tts)
        delete tts;

    SET_NUMBER(0, 0);
    RETURN_NUMBER(0);
END_IMPL
//=====================================================================================//
// SherpaASRShare(handle) -> address (number) that other workers can attach to
CONCEPT_FUNCTION_IMPL(SherpaASRShare, 1)
    T_HANDLE(SherpaASRShare, 0)

    SherpaAsrRef *asr = (SherpaAsrRef *)GET_POINTER(sherpa_asr, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!asr)
        return (void *)"SherpaASRShare: invalid handle";

    SherpaShared<SherpaAsrRef> *shared = new SherpaShared<SherpaAsrRef>{SHARED_ASR_TAG, *asr};
    RETURN_NUMBER((intptr_t)shared);
END_IMPL
//=====================================================================================//
// SherpaASRAttach(address) -> handle of this worker for the shared model
CONCEPT_FUNCTION_IMPL(SherpaASRAttach, 1)
    T_HANDLE(SherpaASRAttach, 0)

    SherpaShared<SherpaAsrRef> *shared = (SherpaShared<SherpaAsrRef> *)(intptr_t)PARAM(0);
    if (shared->tag != SHARED_ASR_TAG)
        return (void *)"SherpaASRAttach: not a shared ASR address";

    SherpaAsrRef *handle = new SherpaAsrRef(shared->model);
    RETURN_NUMBER(MAP_POINTER(sherpa_asr, handle, PARAMETERS->HANDLER));
END_IMPL
//=====================================================================================//
// SherpaASRUnshare(address): the address can't be used after this call.
// Workers already attached keep the model until they call SherpaASRDone.
CONCEPT_FUNCTION_IMPL(SherpaASRUnshare, 1)
    T_NUMBER(SherpaASRUnshare, 0)

    SherpaShared<SherpaAsrRef> *shared = (SherpaShared<SherpaAsrRef> *)(intptr_t)PARAM(0);
    if ((shared) && (shared->tag == SHARED_ASR_TAG)) {
        shared->tag = 0;
        delete shared;
    }

    SET_NUMBER(0, 0);
    RETURN_NUMBER(0);
END_IMPL
//=====================================================================================//
// SherpaTTSShare(handle) -> address (number) that other workers can attach to
CONCEPT_FUNCTION_IMPL(SherpaTTSShare, 1)
    T_HANDLE(SherpaTTSShare, 0)

    SherpaTtsRef *tts = (SherpaTtsRef *)GET_POINTER(sherpa_tts, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!tts)
        return (void *)"SherpaTTSShare: invalid handle";

    SherpaShared<SherpaTtsRef> *shared = new SherpaShared<SherpaTtsRef>{SHARED_TTS_TAG, *tts};
    RETURN_NUMBER((intptr_t)shared);
END_IMPL
//=====================================================================================//
// SherpaTTSAttach(address) -> handle of this worker for the shared model
CONCEPT_FUNCTION_IMPL(SherpaTTSAttach, 1)
    T_HANDLE(SherpaTTSAttach, 0)

    SherpaShared<SherpaTtsRef> *shared = (SherpaShared<SherpaTtsRef> *)(intptr_t)PARAM(0);
    if (shared->tag != SHARED_TTS_TAG)
        return (void *)"SherpaTTSAttach: not a shared TTS address";

    SherpaTtsRef *handle = new SherpaTtsRef(shared->model);
    RETURN_NUMBER(MAP_POINTER(sherpa_tts, handle, PARAMETERS->HANDLER));
END_IMPL
//=====================================================================================//
// SherpaTTSUnshare(address): the address can't be used after this call.
// Workers already attached keep the model until they call SherpaTTSDone.
CONCEPT_FUNCTION_IMPL(SherpaTTSUnshare, 1)
    T_NUMBER(SherpaTTSUnshare, 0)

    SherpaShared<SherpaTtsRef> *shared = (SherpaShared<SherpaTtsRef> *)(intptr_t)PARAM(0);
    if ((shared) && (shared->tag == SHARED_TTS_TAG)) {
        shared->tag = 0;
        delete shared;
    }

    SET_NUMBER(0, 0);
    RETURN_NUMBER(0);
END_IMPL
//=====================================================================================//
