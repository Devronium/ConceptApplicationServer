#ifndef __LIBRARY_H
#define __LIBRARY_H

// user definition ...

extern "C" {
    CONCEPT_DLL_API ON_CREATE_CONTEXT  MANAGEMENT_PARAMETERS;
    CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS;

    CONCEPT_FUNCTION(fulltext_open);
    CONCEPT_FUNCTION(fulltext_add);
    CONCEPT_FUNCTION(fulltext_remove);
    CONCEPT_FUNCTION(fulltext_flush);
    CONCEPT_FUNCTION(fulltext_close);

    CONCEPT_FUNCTION(fulltext_search);
    CONCEPT_FUNCTION(fulltext_optimize);
    CONCEPT_FUNCTION(fulltext_set_memory_limit);
}
#endif // __LIBRARY_H
