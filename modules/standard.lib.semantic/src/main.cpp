//------------ standard header -----------------------------------//
#include "stdlibrary.h"
//------------ end of standard header ----------------------------//
#include "library.h"
#include <stdlib.h>
#include <string.h>
extern "C" {
    #include "phrase_curve.h"
}
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_CREATE_CONTEXT MANAGEMENT_PARAMETERS {
    DEFINE_SCONSTANT("POLY_KEEP_ALL", "0");
    DEFINE_SCONSTANT("POLY_SKIP_STOPWORDS", "1");
    DEFINE_SCONSTANT("PHRASE_FIX_TYPOS", "2");
    DEFINE_SCONSTANT("PHRASE_HEARD", "4");

    DEFINE_SCONSTANT("PHRASE_DOC_AUTO", "0");
    DEFINE_SCONSTANT("PHRASE_DOC_MARKDOWN", "1");
    DEFINE_SCONSTANT("PHRASE_DOC_PLAIN", "2");
    DEFINE_SCONSTANT("PHRASE_DOC_KEEP_CODE", "4");
    DEFINE_SCONSTANT("PHRASE_DOC_HEADING_IN_TEXT", "8");
    DEFINE_SCONSTANT("PHRASE_DOC_OVERLAP", "16");
    DEFINE_SCONSTANT("PHRASE_DOC_HTML", "32");
    DEFINE_SCONSTANT("PHRASE_DOC_HTML_ALL", "64");
    DEFINE_SCONSTANT("PHRASE_DOC_PDF", "128");
    DEFINE_SCONSTANT("PHRASE_DOC_ODT", "512");
    DEFINE_SCONSTANT("PHRASE_DOC_DOCX", "256");

    DEFINE_SCONSTANT("PHRASE_STRUCT_NUM_TRANSLATE", "1");
    DEFINE_SCONSTANT("PHRASE_STRUCT_NUM_CONCAT", "2");
    DEFINE_SCONSTANT("PHRASE_STRUCT_NUM_ARRAY", "4");
    DEFINE_SCONSTANT("PHRASE_STRUCT_SPECULATE", "8");
    DEFINE_SCONSTANT("PHRASE_STRUCT_OLD_LEI", "16");

    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS {
    return 0;
}
//---------------------------------------------------------------------------
// Common part of the *_bestmatch functions. all / heard: parameters that
// receive the score of every phrase and the corrected text, NULL = not given.
static char *BestMatch(const char *text, void *list, const PhraseBestOpt *opt, void *all, NUMBER *similarity, char **heard, INVOKE_CALL Invoke) {
    INTEGER count = Invoke(INVOKE_GET_ARRAY_COUNT, list);
    char *result = NULL;
    double score = 0;

    *similarity = 0;
    if (count <= 0)
        return NULL;

    const char **phrases = (const char **)calloc(count, sizeof(const char *));
    double *scores = (double *)calloc(count, sizeof(double));
    if ((phrases) && (scores)) {
        for (INTEGER i = 0; i < count; i ++) {
            char *str = 0;
            NUMBER number;
            INTEGER type = -1;

            Invoke(INVOKE_GET_ARRAY_ELEMENT, list, i, &type, &str, &number);
            if ((type == VARIABLE_STRING) && (str) && (str[0]))
                phrases[i] = str;
        }
        int index = phrase_bestmatch(text, phrases, (size_t)count, opt, scores, &score, heard);
        if (all) {
            for (INTEGER i = 0; i < count; i ++) {
                if (scores[i] > opt->threshold)
                    Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, all, phrases[i], VARIABLE_NUMBER, "", (NUMBER)scores[i]);
            }
        }
        if (index >= 0) {
            result = strdup(phrases[index]);
            *similarity = score;
        }
    }
    free(phrases);
    free(scores);
    return result;
}
//---------------------------------------------------------------------------
// phrase_polyline_similarity_bestmatch(text, array phrases[, threshold[,
//     var similarity[, lang[, flags[, min_segment_len[, var scores[,
//     var heard_as]]]]]]])
//   flags with PHRASE_HEARD: the phrases also serve to correct the text
//   ("in genta" -> "urgenta"); heard_as is then the corrected text, when the
//   result comes from it, else ""
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_polyline_similarity_bestmatch, 2, 9)
    T_STRING(phrase_polyline_similarity_bestmatch, 0)
    T_ARRAY(phrase_polyline_similarity_bestmatch, 1)

    PhraseBestOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.min_ratio = 1;

    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 2)
        opt.threshold = PARAM(2);
    }
    if (PARAMETERS_COUNT > 4) {
        T_STRING(phrase_polyline_similarity_bestmatch, 4)
        opt.lang = PARAM(4);
        if ((opt.lang) && (!opt.lang[0]))
            opt.lang = NULL;
    }
    if (PARAMETERS_COUNT > 5) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 5)
        opt.flags = (int)PARAM_INT(5);
    }
    if (PARAMETERS_COUNT > 6) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 6)
        opt.min_ratio = PARAM(6);
    }
    if (PARAMETERS_COUNT > 7) {
        CREATE_ARRAY(PARAMETER(7));
    }

    NUMBER similarity = 0;
    char *heard = NULL;
    char *val = BestMatch(PARAM(0), PARAMETER(1), &opt, (PARAMETERS_COUNT > 7) ? PARAMETER(7) : NULL, &similarity, &heard, Invoke);

    if (PARAMETERS_COUNT > 3) {
        SET_NUMBER(3, similarity);
    }
    if (PARAMETERS_COUNT > 8) {
        SET_STRING(8, heard ? heard : "");
    }
    RETURN_STRING(val ? val : "");

    free(val);
    free(heard);
END_IMPL
//---------------------------------------------------------------------------
// phrase_curve_similarity_bestmatch(text, array phrases[, threshold[,
//     var similarity[, lang[, var scores[, flags[, var heard_as]]]]]])
//   flags: only PHRASE_HEARD counts here, see above
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_curve_similarity_bestmatch, 2, 8)
    T_STRING(phrase_curve_similarity_bestmatch, 0)
    T_ARRAY(phrase_curve_similarity_bestmatch, 1)

    PhraseBestOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.min_ratio = 1;
    opt.curves = 1;

    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_curve_similarity_bestmatch, 2)
        opt.threshold = PARAM(2);
    }
    if (PARAMETERS_COUNT > 4) {
        T_STRING(phrase_curve_similarity_bestmatch, 4)
        opt.lang = PARAM(4);
        if ((opt.lang) && (!opt.lang[0]))
            opt.lang = NULL;
    }
    if (PARAMETERS_COUNT > 5) {
        CREATE_ARRAY(PARAMETER(5));
    }
    if (PARAMETERS_COUNT > 6) {
        T_NUMBER(phrase_curve_similarity_bestmatch, 6)
        opt.flags = (int)PARAM_INT(6);
    }

    NUMBER similarity = 0;
    char *heard = NULL;
    char *val = BestMatch(PARAM(0), PARAMETER(1), &opt, (PARAMETERS_COUNT > 5) ? PARAMETER(5) : NULL, &similarity, &heard, Invoke);

    if (PARAMETERS_COUNT > 3) {
        SET_NUMBER(3, similarity);
    }
    if (PARAMETERS_COUNT > 7) {
        SET_STRING(7, heard ? heard : "");
    }
    RETURN_STRING(val ? val : "");

    free(val);
    free(heard);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_polyline_similarity, 2, 4)
    T_STRING(phrase_polyline_similarity, 0)
    T_STRING(phrase_polyline_similarity, 1)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 2) {
        T_STRING(phrase_polyline_similarity, 2)
        lang = PARAM(2);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    int flags = 0;
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(phrase_polyline_similarity, 3)
        flags = (int)PARAM_INT(3);
    }
    Curve a;
    Curve b;

    if (phrase_to_polyline(PARAM(0), &a, lang, flags) <= 0) {
        RETURN_NUMBER(0);
        return 0;
    }
    if (phrase_to_polyline(PARAM(1), &b, lang, flags) <= 0) {
        curve_free(&a);
        RETURN_NUMBER(0);
        return 0;
    }

    NUMBER n = polyline_similarity(&a, &b);

    curve_free(&a);
    curve_free(&b);

    RETURN_NUMBER(n);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_curve_similarity, 2, 3)
    T_STRING(phrase_curve_similarity, 0)
    T_STRING(phrase_curve_similarity, 1)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 2) {
        T_STRING(phrase_curve_similarity, 2)
        lang = PARAM(2);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    Curve a;
    Curve b;

    if (phrase_to_curve(PARAM(0), &a, lang) <= 0) {
        RETURN_NUMBER(0);
        return 0;
    }
    if (phrase_to_curve(PARAM(1), &b, lang) <= 0) {
        curve_free(&a);
        RETURN_NUMBER(0);
        return 0;
    }

    NUMBER n = curve_similarity(&a, &b);

    curve_free(&a);
    curve_free(&b);

    RETURN_NUMBER(n);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(phrase_detect_language, 1)
    T_STRING(phrase_detect_language, 0)

    const char *lang = phrase_detect_language(PARAM(0));

    RETURN_STRING(lang);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_word_exists, 1, 2)
    T_STRING(phrase_word_exists, 0)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 1) {
        T_STRING(phrase_word_exists, 1)
        lang = PARAM(1);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    int n = phrase_word_exists(PARAM(0), lang);
    RETURN_NUMBER(n);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_words_exists, 1, 2)
    T_STRING(phrase_words_exists, 0)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 1) {
        T_STRING(phrase_words_exists, 1)
        lang = PARAM(1);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    NUMBER n = phrase_words_exists(PARAM(0), lang);
    RETURN_NUMBER(n);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_correct, 2, 4);
    T_STRING(phrase_correct, 0)
    T_ARRAY(phrase_correct, 1)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 2) {
        T_STRING(phrase_correct, 2)
        lang = PARAM(2);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    int force = 0;
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(phrase_correct, 3)
        force = PARAM_INT(3);
    }

    char **labels = GetCharList(PARAMETER(1), Invoke);
    if ((labels) && (!labels[0])) {
        delete[] labels;
        labels = NULL;
    }

    char *fixed = phrase_correct(PARAM(0), lang, labels, force);
    if (fixed) {
        RETURN_STRING(fixed);
        free(fixed);
    } else {
        RETURN_STRING("");
    }

    if (labels)
        delete[] labels;
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_document_split, 1, 5);
    T_STRING(phrase_document_split, 0)
    size_t max_words = 0;
    size_t min_words = 0;
    int flags = PHRASE_DOC_AUTO | PHRASE_DOC_OVERLAP;
    if (PARAMETERS_COUNT > 1) {
        T_NUMBER(phrase_document_split, 1)
        max_words = (size_t)PARAM_INT(1);
    }
    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_document_split, 2)
        min_words = (size_t)PARAM_INT(2);
    }
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(phrase_document_split, 3)
        flags = PARAM_INT(3);
    }
    if (PARAMETERS_COUNT > 4) {
        CREATE_ARRAY(PARAMETER(4));
    }

    CREATE_ARRAY(RESULT);

    size_t count = 0;
    // the _buffer version: DOCX, ODT and PDF files contain NUL bytes
    PhraseChunk *chunks = phrase_document_split_buffer(PARAM(0), (size_t)PARAM_LEN(0), &count, max_words, min_words, flags);
    if (chunks) {
        for (size_t i = 0; i < count; i ++) {
            Invoke(INVOKE_SET_ARRAY_ELEMENT, RESULT, (INTEGER)i, VARIABLE_STRING, chunks[i].text, (NUMBER)0);
            if (PARAMETERS_COUNT > 4) {

                void *newpData = 0;
                Invoke(INVOKE_ARRAY_VARIABLE, PARAMETER(4), (INTEGER)i, &newpData);

                CREATE_ARRAY(newpData);

                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "text", VARIABLE_STRING, chunks[i].text, (NUMBER)0);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "heading", VARIABLE_STRING, chunks[i].heading, (NUMBER)0);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "offset", VARIABLE_NUMBER, (const char *)"", (NUMBER)chunks[i].offset);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "length", VARIABLE_NUMBER, (const char *)"", (NUMBER)chunks[i].length);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "line", VARIABLE_NUMBER, (const char *)"", (NUMBER)chunks[i].line);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "page", VARIABLE_NUMBER, (const char *)"", (NUMBER)chunks[i].page);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "n_words", VARIABLE_NUMBER, (const char *)"", (NUMBER)chunks[i].n_words);

            }
        }
        phrase_document_free(chunks);
    }
END_IMPL
//---------------------------------------------------------------------------
// phrase_structurize(template, text[, lang[, flags[, known]]])
//   known: JSON object with what was collected before, usually the former
//   result ("" = nothing yet); fields the template does not have are ignored,
//   except "$now": "2026-12-31T09:20", the moment "maine" is counted from
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_structurize, 2, 5)
    T_STRING(phrase_structurize, 0)
    T_STRING(phrase_structurize, 1)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 2) {
        T_STRING(phrase_structurize, 2)
        lang = PARAM(2);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }

    int flags = 0;
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(phrase_structurize, 3)
        flags = (int)PARAM_INT(3);
    }

    const char *known = NULL;
    if (PARAMETERS_COUNT > 4) {
        T_STRING(phrase_structurize, 4)
        known = PARAM(4);
    }

    char *json = phrase_structurize_known(PARAM(0), PARAM(1), lang, flags, known);

    if (json) {
        RETURN_STRING(json);
        free(json);
    } else {
        RETURN_STRING("");
    }
END_IMPL
//---------------------------------------------------------------------------
// phrase_name_add(type, name[, lang]): "@type" in a template then finds the name.
// Call it at start-up. Returns 0, or -1 on error.
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_name_add, 2, 3)
    T_STRING(phrase_name_add, 0)
    T_STRING(phrase_name_add, 1)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 2) {
        T_STRING(phrase_name_add, 2)
        lang = PARAM(2);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }

    RETURN_NUMBER(phrase_name_add(PARAM(0), PARAM(1), lang));
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_svg, 1, 2)
    T_ARRAY(phrase_svg, 0);
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 1) {
        T_STRING(phrase_words_exists, 1)
        lang = PARAM(1);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }

    Curve *curves = NULL;
    INTEGER count = Invoke(INVOKE_GET_ARRAY_COUNT, PARAMETER(0));
    if (count <= 0) {
        RETURN_STRING("");
        return 0;
    }
    curves = (Curve *)malloc(sizeof(Curve) * count);
    INTEGER curves_count = 0;
    for (INTEGER i = 0; i < count; i ++) {
        char *str = 0;
        NUMBER number;
        INTEGER type = -1;

        Invoke(INVOKE_GET_ARRAY_ELEMENT, PARAMETER(0), i, &type, &str, &number);
        if ((type == VARIABLE_STRING) && (str) && (str[0])) {
            if (phrase_to_curve(str, &curves[curves_count], lang) > 0) {
                curves_count ++;
            }
        }
    }

    if (!curves_count) {
        free(curves);
        RETURN_STRING("");
        return 0;
    }
    char *svg = phrase_curves_to_svg(curves, curves_count);

    for (INTEGER i = 0; i < curves_count; i ++)
        curve_free(&curves[i]);
    free(curves);

    if (svg) {
        RETURN_STRING(svg);
        free(svg);
    } else {
        RETURN_STRING("");
    }
END_IMPL
//---------------------------------------------------------------------------
// phrase_match_labels(text, array labels[, lang[, flags[, var info]]])
//   labels: "name" or "name(expression|expression)"
//   returns the name of the best label ("" = none); info receives "index",
//   "score", "second" (name of the runner-up), "second_index", "second_score"
//   and "margin"; with PHRASE_HEARD in flags also "corrected" (1 = the match was
//   found in the corrected text: better ask before acting on it) and "heard_as"
//   (that text)
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_match_labels, 2, 5)
    T_STRING(phrase_match_labels, 0)
    T_ARRAY(phrase_match_labels, 1)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 2) {
        T_STRING(phrase_match_labels, 2)
        lang = PARAM(2);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    int flags = 0;
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(phrase_match_labels, 3)
        flags = (int)PARAM_INT(3);
    }
    if (PARAMETERS_COUNT > 4) {
        CREATE_ARRAY(PARAMETER(4));
    }

    PhraseMatch m;
    memset(&m, 0, sizeof(m));
    m.index = m.second = -1;

    INTEGER count = Invoke(INVOKE_GET_ARRAY_COUNT, PARAMETER(1));
    const char **labels = NULL;
    if (count > 0)
        labels = (const char **)calloc(count, sizeof(const char *));

    if (labels) {
        for (INTEGER i = 0; i < count; i ++) {
            char *str = 0;
            NUMBER number;
            INTEGER type = -1;

            Invoke(INVOKE_GET_ARRAY_ELEMENT, PARAMETER(1), i, &type, &str, &number);
            if ((type == VARIABLE_STRING) && (str) && (str[0]))
                labels[i] = str;
        }
        phrase_match_labels(PARAM(0), labels, (size_t)count, lang, flags, &m);
    }

    char *name = (m.index >= 0) ? phrase_label_name(labels[m.index]) : NULL;
    char *second = (m.second >= 0) ? phrase_label_name(labels[m.second]) : NULL;

    if (PARAMETERS_COUNT > 4) {
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "index", VARIABLE_NUMBER, (const char *)"", (NUMBER)m.index);
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "score", VARIABLE_NUMBER, (const char *)"", (NUMBER)m.score);
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "second", VARIABLE_STRING, (const char *)(second ? second : ""), (NUMBER)0);
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "second_index", VARIABLE_NUMBER, (const char *)"", (NUMBER)m.second);
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "second_score", VARIABLE_NUMBER, (const char *)"", (NUMBER)m.second_score);
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "margin", VARIABLE_NUMBER, (const char *)"", (NUMBER)m.margin);

        char *heard = (m.corrected) ? phrase_heard_as(PARAM(0), labels, (size_t)count, lang) : NULL;
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "corrected", VARIABLE_NUMBER, (const char *)"", (NUMBER)m.corrected);
        Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(4), "heard_as", VARIABLE_STRING, (const char *)(heard ? heard : ""), (NUMBER)0);
        free(heard);
    }

    RETURN_STRING(name);

    free(name);
    free(second);
    free(labels);
END_IMPL
//---------------------------------------------------------------------------
// phrase_alias_add(word, english_headword, lang): true on success. Call it at
// start-up, before other threads compare phrases.
CONCEPT_FUNCTION_IMPL(phrase_alias_add, 3)
    T_STRING(phrase_alias_add, 0)
    T_STRING(phrase_alias_add, 1)
    T_STRING(phrase_alias_add, 2)

    RETURN_NUMBER(phrase_alias_add(PARAM(0), PARAM(1), PARAM(2)) == 0);
END_IMPL
//---------------------------------------------------------------------------
// phrase_index_create(array phrases[, lang[, flags]]): handle of an index for
// phrase_index_search(), 0 on error. Build it once and keep it.
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_index_create, 1, 3)
    T_ARRAY(phrase_index_create, 0)
    const char *lang = NULL;
    if (PARAMETERS_COUNT > 1) {
        T_STRING(phrase_index_create, 1)
        lang = PARAM(1);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    int flags = 0;
    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_index_create, 2)
        flags = (int)PARAM_INT(2);
    }

    INTEGER count = Invoke(INVOKE_GET_ARRAY_COUNT, PARAMETER(0));
    const char **phrases = NULL;
    if (count > 0) {
        phrases = (const char **)calloc(count, sizeof(const char *));
        if (!phrases) {
            RETURN_NUMBER(0);
            return 0;
        }
        for (INTEGER i = 0; i < count; i ++) {
            char *str = 0;
            NUMBER number;
            INTEGER type = -1;

            Invoke(INVOKE_GET_ARRAY_ELEMENT, PARAMETER(0), i, &type, &str, &number);
            if ((type == VARIABLE_STRING) && (str))
                phrases[i] = str;
        }
    }
    PhraseIndex *index = phrase_index_new(phrases, (count > 0) ? (size_t)count : 0, lang, flags);
    free(phrases);

    RETURN_NUMBER((SYS_INT)index);
END_IMPL
//---------------------------------------------------------------------------
// phrase_index_add(handle, phrase): its position, -1 on error
CONCEPT_FUNCTION_IMPL(phrase_index_add, 2)
    T_NUMBER(phrase_index_add, 0)
    T_STRING(phrase_index_add, 1)

    RETURN_NUMBER(phrase_index_add((PhraseIndex *)(SYS_INT)PARAM(0), PARAM(1)));
END_IMPL
//---------------------------------------------------------------------------
// phrase_index_search(handle, text[, max = 1[, threshold = 0[,
//                     segmentation_threshold = 0]]])
//   returns an array of arrays, best first: "index" (position in the list the
//   index was made from), "score", "ratio"
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_index_search, 2, 5)
    T_NUMBER(phrase_index_search, 0)
    T_STRING(phrase_index_search, 1)
    PhraseIndex *index = (PhraseIndex *)(SYS_INT)PARAM(0);
    size_t max = 1;
    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_index_search, 2)
        max = (PARAM(2) >= 1) ? (size_t)PARAM(2) : 1;
    }
    NUMBER threshold = 0;
    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(phrase_index_search, 3)
        threshold = PARAM(3);
    }
    NUMBER segmentation_threshold = 0;
    if (PARAMETERS_COUNT > 4) {
        T_NUMBER(phrase_index_search, 4)
        segmentation_threshold = PARAM(4);
    }

    CREATE_ARRAY(RESULT);

    if (max > phrase_index_count(index))
        max = phrase_index_count(index);
    if (max) {
        PhraseHit *hits = (PhraseHit *)malloc(max * sizeof(PhraseHit));
        if (hits) {
            size_t n = phrase_index_search(index, PARAM(1), threshold, segmentation_threshold, hits, max);
            for (size_t i = 0; i < n; i ++) {
                void *newpData = 0;
                Invoke(INVOKE_ARRAY_VARIABLE, RESULT, (INTEGER)i, &newpData);

                CREATE_ARRAY(newpData);

                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "index", VARIABLE_NUMBER, (const char *)"", (NUMBER)hits[i].index);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "score", VARIABLE_NUMBER, (const char *)"", (NUMBER)hits[i].score);
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "ratio", VARIABLE_NUMBER, (const char *)"", (NUMBER)hits[i].ratio);
            }
            free(hits);
        }
    }
END_IMPL
//---------------------------------------------------------------------------
// phrase_index_free(var handle)
CONCEPT_FUNCTION_IMPL(phrase_index_free, 1)
    T_NUMBER(phrase_index_free, 0)

    phrase_index_free((PhraseIndex *)(SYS_INT)PARAM(0));
    SET_NUMBER(0, 0);
    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
