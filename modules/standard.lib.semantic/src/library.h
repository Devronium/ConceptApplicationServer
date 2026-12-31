#ifndef __LIBRARY_H
#define __LIBRARY_H

// user definition ...

extern "C" {
    CONCEPT_DLL_API ON_CREATE_CONTEXT  MANAGEMENT_PARAMETERS;
    CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS;

    CONCEPT_FUNCTION(phrase_polyline_similarity_bestmatch);
    CONCEPT_FUNCTION(phrase_curve_similarity_bestmatch);
    CONCEPT_FUNCTION(phrase_polyline_similarity);
    CONCEPT_FUNCTION(phrase_curve_similarity);

    CONCEPT_FUNCTION(phrase_match_labels);
    CONCEPT_FUNCTION(phrase_alias_add);

    CONCEPT_FUNCTION(phrase_index_create);
    CONCEPT_FUNCTION(phrase_index_add);
    CONCEPT_FUNCTION(phrase_index_search);
    CONCEPT_FUNCTION(phrase_index_free);

    CONCEPT_FUNCTION(phrase_detect_language);
    CONCEPT_FUNCTION(phrase_word_exists);
    CONCEPT_FUNCTION(phrase_words_exists);

    CONCEPT_FUNCTION(phrase_correct);
    CONCEPT_FUNCTION(phrase_document_split);

    CONCEPT_FUNCTION(phrase_structurize);
    CONCEPT_FUNCTION(phrase_name_add);

    CONCEPT_FUNCTION(phrase_svg);
}
#endif // __LIBRARY_H
