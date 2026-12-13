//------------ standard header -----------------------------------//
#include "stdlibrary.h"
//------------ end of standard header ----------------------------//
#include "library.h"
#include <stdlib.h>
extern "C" {
    #include "phrase_curve.h"
}
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_CREATE_CONTEXT MANAGEMENT_PARAMETERS {
    DEFINE_SCONSTANT("POLY_KEEP_ALL", "0");
    DEFINE_SCONSTANT("POLY_SKIP_STOPWORDS", "1");
    DEFINE_SCONSTANT("PHRASE_FIX_TYPOS", "2");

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

    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS {
    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_polyline_similarity_bestmatch, 2, 8)
    T_STRING(phrase_polyline_similarity_bestmatch, 0)
    T_ARRAY(phrase_polyline_similarity_bestmatch, 1)

    NUMBER threshold = 0;
    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 2)
        threshold = PARAM(2);
    }

    const char *lang = NULL;
    if (PARAMETERS_COUNT > 4) {
        T_STRING(phrase_polyline_similarity_bestmatch, 4)
        lang = PARAM(4);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }
    int flags = 0;
    if (PARAMETERS_COUNT > 5) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 5)
        flags = (int)PARAM_INT(5);
    }

    NUMBER min_segment_len = 1;
    if (PARAMETERS_COUNT > 6) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 6)
        min_segment_len = PARAM(6);
    }

    Curve a;
    if (PARAMETERS_COUNT > 7) {
        CREATE_ARRAY(PARAMETER(7));
    }
    if (phrase_to_polyline(PARAM(0), &a, lang, flags) <= 0) {
        if (PARAMETERS_COUNT > 3) {
            SET_NUMBER(3, 0)
        }
        RETURN_STRING("");
        return 0;
    }

    const char *val = "";
    NUMBER similarity = 0;

    INTEGER count = Invoke(INVOKE_GET_ARRAY_COUNT, PARAMETER(1));
    for (INTEGER i = 0; i < count; i ++) {
        Curve b;

        char *str = 0;
        NUMBER number;
        INTEGER type = -1;

        Invoke(INVOKE_GET_ARRAY_ELEMENT, PARAMETER(1), i, &type, &str, &number);
        if ((type == VARIABLE_STRING) && (str) && (str[0])) {
            int words = phrase_to_polyline(str, &b, lang, flags);
            if (words >= 0) {
                if (words > 0) {
                    double segment_ratio = 1.0;
                    NUMBER n;
                    if (min_segment_len < 1)
                        n = polyline_similarity_ex(&a, &b, threshold, &segment_ratio, NULL);
                    else
                        n = polyline_similarity(&a, &b);
                    if ((n > threshold) && (segment_ratio >= min_segment_len)) {
                        if (PARAMETERS_COUNT > 7)
                            Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(7), str, VARIABLE_NUMBER, "", n);

                        if (similarity < n) {
                            similarity = n;
                            val = str;
                        }
                    }
                }
                curve_free(&b);
            }
        }
    }

    curve_free(&a);

    if (PARAMETERS_COUNT > 3) {
        SET_NUMBER(3, similarity);
    }
    RETURN_STRING(val);

END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_curve_similarity_bestmatch, 2, 6)
    T_STRING(phrase_curve_similarity_bestmatch, 0)
    T_ARRAY(phrase_curve_similarity_bestmatch, 1)

    NUMBER threshold = 0;
    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(phrase_polyline_similarity_bestmatch, 2)
        threshold = PARAM(2);
    }

    const char *lang = NULL;
    if (PARAMETERS_COUNT > 4) {
        T_STRING(phrase_curve_similarity_bestmatch, 4)
        lang = PARAM(4);
        if ((lang) && (!lang[0]))
            lang = NULL;
    }

    if (PARAMETERS_COUNT > 5) {
        CREATE_ARRAY(PARAMETER(5));
    }

    Curve a;

    if (phrase_to_curve(PARAM(0), &a, lang) <= 0) {
        if (PARAMETERS_COUNT > 3) {
            SET_NUMBER(3, 0)
        }

        RETURN_STRING("");
        return 0;
    }

    const char *val = "";
    NUMBER similarity = 0;

    INTEGER count = Invoke(INVOKE_GET_ARRAY_COUNT, PARAMETER(1));
    for (INTEGER i = 0; i < count; i ++) {
        Curve b;

        char *str = 0;
        NUMBER number;
        INTEGER type = -1;

        Invoke(INVOKE_GET_ARRAY_ELEMENT, PARAMETER(1), i, &type, &str, &number);
        if ((type == VARIABLE_STRING) && (str) && (str[0])) {
            int words = phrase_to_curve(str, &b, lang);
            if (words >= 0) {
                if (words > 0) {
                    NUMBER n = curve_similarity(&a, &b);
                    if (n > threshold) {
                        if (PARAMETERS_COUNT > 5)
                            Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, PARAMETER(5), str, VARIABLE_NUMBER, "", n);

                        if (similarity < n) {
                            similarity = n;
                            val = str;
                        }
                    }
                }
                curve_free(&b);
            }
        }
    }

    curve_free(&a);

    if (PARAMETERS_COUNT > 3) {
        SET_NUMBER(3, similarity);
    }
    RETURN_STRING(val);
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
    PhraseChunk *chunks = phrase_document_split(PARAM(0), &count, max_words, min_words, flags);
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
                Invoke(INVOKE_SET_ARRAY_ELEMENT_BY_KEY, newpData, "n_words", VARIABLE_NUMBER, (const char *)"", (NUMBER)chunks[i].n_words);

            }
        }
        phrase_document_free(chunks);
    }
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(phrase_structurize, 2, 4)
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

    char *json = phrase_structurize_ex(PARAM(0), PARAM(1), lang, flags);

    if (json) {
        RETURN_STRING(json);
        free(json);
    } else {
        RETURN_STRING("");
    }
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
