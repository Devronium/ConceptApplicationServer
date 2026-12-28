#include "Optimizer.h"
#include "AnsiException.h"
#include "SHManager.h"
#include "ConceptInterpreter.h"

POOLED_IMPLEMENTATION(Optimizer)

#define MY_ABS2(X)        ((X < 0) ? -X : X)
#define MY_STATIC(X)      ((X != VARIABLE_STRING) && (X != VARIABLE_NUMBER)) ? VARIABLE_NUMBER : X

#define MY_ABS(X)         MY_STATIC(MY_ABS2(X))

#define PUSH_CHAR(VAR)    char VAR_PUSHED = VAR;
#define POP_CHAR(VAR)     VAR             = VAR_PUSHED;

#define MAKE_NULL(AE)    AE.TYPE = 0; AE.ID = 0;

#define END_WHILE_CYCLE(TEMP_ST_POS, NOT_TRUE_POS)                                                       \
    {                                                                                                    \
        int __d_i, __l_i;                                                                                \
        __l_i = helper->CONTINUE_Elements->Count();                                                      \
        if (__l_i) {                                                                                     \
            for (__d_i = 0; __d_i < __l_i; __d_i++) {                                                    \
                OptimizedElement *CONTINUE_Element = (OptimizedElement *)helper->CONTINUE_Elements->Item(__d_i); \
                CONTINUE_Element->OperandReserved.ID = TEMP_ST_POS;                                      \
            }                                                                                            \
        }                                                                                                \
        delete helper->CONTINUE_Elements;                                                                \
        helper->CONTINUE_Elements = PUSHED_CONTINUE_Elements;                                            \
        __l_i             = helper->BREAK_Elements->Count();                                             \
        if (__l_i) {                                                                                     \
            for (__d_i = 0; __d_i < __l_i; __d_i++) {                                                    \
                OptimizedElement *BREAK_Element = (OptimizedElement *)helper->BREAK_Elements->Item(__d_i); \
                BREAK_Element->OperandReserved.ID = NOT_TRUE_POS;                                        \
            }                                                                                            \
        }                                                                                                \
        delete helper->BREAK_Elements;                                                                   \
        helper->BREAK_Elements = PUSHED_BREAK_Elements;                                                  \
    }

#define END_SWITCH(NOT_TRUE_POS)                                                                   \
    {                                                                                              \
        int __d_i, __l_i;                                                                          \
        __l_i = helper->BREAK_Elements->Count();                                                   \
        if (__l_i) {                                                                               \
            for (__d_i = 0; __d_i < __l_i; __d_i++) {                                              \
                OptimizedElement *BREAK_Element = (OptimizedElement *)helper->BREAK_Elements->Item(__d_i); \
                BREAK_Element->OperandReserved.ID = NOT_TRUE_POS;                                  \
            }                                                                                      \
        }                                                                                          \
        delete helper->BREAK_Elements;                                                             \
        helper->BREAK_Elements = PUSHED_BREAK_Elements;                                            \
    }

class TempVariableManagerBase {
    int        *variables;
    int        var_size;
    int        pos;
    DoubleList *VDList;
public:
    TempVariableManagerBase(DoubleList *vlist) {
        VDList    = vlist;
        variables = NULL;
        var_size  = 0;
        pos       = 0;
    }

    void Reset() {
        pos = 0;
    }

    int GetVar() {
        if (pos >= var_size) {
            int orig = var_size;
            var_size += 16;

            variables = (int *)realloc(variables, sizeof(int) * var_size);
            for (int i = orig; i < var_size; i++)
                variables[i] = 0;
        }
        int res = variables[pos];
        if (!res) {
            VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
            VD->BY_REF = 0;
            VD->value  = NULL_STRING;
            VD->nValue = 0;
            VD->USED   = -2;

            VD->TYPE = VARIABLE_NUMBER;
            VDList->Add(VD, DATA_VAR_DESCRIPTOR);
            res            = VDList->Count();
            variables[pos] = res;
        }
        pos++;
        return res;
    }
    
    ~TempVariableManagerBase() {
        if (variables)
            free(variables);
    }
};

struct TempVariableManagerVars {
    INTEGER *vars;
    INTEGER var_len;
};

struct TempVariableLevelManagerVars {
    unsigned char *vars;
    INTEGER var_len;
};

class TempVariableLevelManager {
protected:
    TempVariableLevelManagerVars *left_vars;
    INTEGER left_var_len;
public:
    TempVariableLevelManager *parent;

    TempVariableLevelManager() {
        left_vars = NULL;
        left_var_len = 0;
        parent = NULL;
    }

    int is_defined(int left_id, int right_id) {
        if ((left_id <= 0) || (right_id <= 0))
            return 0;

        if (left_id <= left_var_len) {
            TempVariableLevelManagerVars *vars = &left_vars[left_id - 1];
            if ((right_id <= vars->var_len) && (vars->vars[right_id - 1]))
                return 1;
        }

        return 0;
    }

    int undefine(int left_id, int right_id) {
        if ((left_id <= 0) || (right_id <= 0))
            return 0;

        if (left_id <= left_var_len) {
            TempVariableLevelManagerVars *vars = &left_vars[left_id - 1];
            if ((right_id <= vars->var_len) && (vars->vars[right_id - 1])) {
                vars->vars[right_id - 1] = 0;
                return 1;
            }
        }

        return 0;
    }

    int cache(int left_id, int right_id) {
        if ((left_id <= 0) || (right_id <= 0))
            return 0;

        int old_var_len;
        int target_left = left_id - 1;

        if (left_id <= left_var_len) {
            TempVariableLevelManagerVars *vars = &left_vars[left_id - 1];
            if (right_id <= vars->var_len) {
                vars->vars[right_id - 1] = 1;
                return 1;
            }

            right_id ++;
            old_var_len = vars->var_len;
            vars->var_len = (right_id / 32 + 1) * 32;
            vars->vars = (unsigned char *)realloc(vars->vars, sizeof(unsigned char) * vars->var_len);

            for (int i = old_var_len; i < vars->var_len; i++)
                vars->vars[i] = 0;

            vars->vars[right_id - 2] = 1;
            return 0;
        }

        left_id ++;
        right_id ++;

        old_var_len = left_var_len;
        left_var_len = (left_id / 32 + 1) * 32;
        left_vars = (TempVariableLevelManagerVars *)realloc(left_vars, sizeof(TempVariableLevelManagerVars) * left_var_len);
        for (int i = old_var_len; i < left_var_len; i++) {
            if (i == target_left) {
                left_vars[i].var_len = (right_id / 32 + 1) * 32;
                left_vars[i].vars = (unsigned char *)malloc(sizeof(unsigned char) * left_vars[i].var_len);
                memset(left_vars[i].vars, 0, sizeof(unsigned char) * left_vars[i].var_len);

                left_vars[i].vars[right_id - 2] = 1;
            } else {
                left_vars[i].vars = 0;
                left_vars[i].var_len = 0;
            }
        }
        return 1;
    }

    void reset() {
        if (left_vars) {
            for (int i = 0; i < left_var_len; i++)
                free(left_vars[i].vars);
            free(left_vars);
            left_vars = NULL;
            left_var_len = 0;
        }
    }

    void reset_variable(int left) {
        if ((left > 0) && (left <= left_var_len)) {
            free(left_vars[left - 1].vars);
            left_vars[left - 1].vars = 0;
            left_vars[left - 1].var_len = 0;
        }
    }

    void save(TempVariableLevelManager *saved) {
        saved->reset();
        if (this->left_var_len) {
            saved->left_vars = (TempVariableLevelManagerVars *)malloc(sizeof(TempVariableLevelManagerVars) * this->left_var_len);
            if (saved->left_vars) {
                saved->left_var_len = this->left_var_len;
                for (int i = 0; i < saved->left_var_len; i++) {
                    saved->left_vars[i].var_len = this->left_vars[i].var_len;
                    if (saved->left_vars[i].var_len) {
                        saved->left_vars[i].vars = (unsigned char *)malloc(sizeof(unsigned char) * saved->left_vars[i].var_len);
                        if (!saved->left_vars[i].vars)
                            saved->left_vars[i].var_len = 0;

                        memcpy(saved->left_vars[i].vars, this->left_vars[i].vars, sizeof(unsigned char) * saved->left_vars[i].var_len);
                    } else {
                        saved->left_vars[i].var_len = 0;
                        saved->left_vars[i].vars = NULL;
                    }
                }
            }
        }
    }

    void restore(TempVariableLevelManager *saved) {
        this->reset();
        if ((saved->left_var_len) && (saved->left_vars)) {
            this->left_vars = saved->left_vars;
            this->left_var_len = saved->left_var_len;
        }
        saved->left_vars = NULL;
        saved->left_var_len = 0;
    }

    ~TempVariableLevelManager() {
        this->reset();
    }
};

class TempVariableManager {
protected:
    TempVariableManagerBase pool1;
    TempVariableManagerBase pool2;
    TempVariableManagerVars *left_vars;
    INTEGER left_var_len;
    TempVariableLevelManager *level_manager;
    INTEGER *asg_vars;
    INTEGER asg_var_len;
    unsigned char *temp_vars;
    INTEGER temp_var_len;

    unsigned char *used_count;
    INTEGER used_count_len;
public:
    TempVariableManager(DoubleList *vlist) : pool1(vlist), pool2(vlist) {
        left_vars = NULL;
        left_var_len = 0;
        asg_vars = NULL;
        asg_var_len = 0;
        temp_vars = NULL;
        temp_var_len = 0;
        level_manager = NULL;
        used_count = NULL;
        used_count_len = 0;
    }

    void notify_usage(int var_id) {
        if (var_id <= 0)
            return;

        if (var_id > used_count_len) {
            int old_var_len = used_count_len;
            used_count_len = ((var_id + 1) / 32 + 1) * 32;
            used_count = (unsigned char *)realloc(used_count, sizeof(unsigned char) * used_count_len);

            if (!used_count)
                return;

            for (int i = old_var_len; i < used_count_len; i++)
                used_count[i] = 0;
        }

        if ((used_count) && (used_count[var_id - 1] < 10))
            used_count[var_id - 1] ++;
    }

    int reused(int var_id) {
        if ((!used_count) || (var_id <= 0) || (var_id > used_count_len))
            return 0;

        return (int)used_count[var_id - 1];
    }

    void notify_assign(int var_id, int ignore_first_n_vars, int max_variables) {
        if ((var_id <= 0) || ((max_variables >= 0) && (var_id > max_variables)) || (var_id <= ignore_first_n_vars))
            return;

        if (var_id > asg_var_len) {
            int old_var_len = asg_var_len;
            asg_var_len = ((var_id + 1) / 32 + 1) * 32;
            asg_vars = (INTEGER *)realloc(asg_vars, sizeof(INTEGER) * asg_var_len);

            if (!asg_vars)
                return;

            for (int i = old_var_len; i < asg_var_len; i++)
                asg_vars[i] = 0;
        }

        if (asg_vars)
            asg_vars[var_id - 1] ++;
    }

    int assignments(int var_id) {
        if ((var_id <= 0) || (var_id > asg_var_len))
            return -1;

        return asg_vars[var_id - 1];
    }

    void reserve(int var_id) {
        if (var_id <= 0)
            return;

        if (var_id > temp_var_len) {
            int old_var_len = temp_var_len;
            temp_var_len = ((var_id + 1) / 32 + 1) * 32;
            temp_vars = (unsigned char *)realloc(temp_vars, sizeof(unsigned char) * temp_var_len);

            if (!temp_vars)
                return;

            for (int i = old_var_len; i < temp_var_len; i++)
                temp_vars[i] = 0;
        }

        if (temp_vars)
            temp_vars[var_id - 1] = 1;
    }

    int is_reserved(int var_id) {
        if (var_id <= 0)
            return -1;

        // not a temporary variable
        if (var_id > temp_var_len)
            return 0;

        return temp_vars[var_id - 1];
    }

    void push_level(TempVariableLevelManager *level) {
        if (level) {
            level->parent = level_manager;
            level_manager = level;
        }
    }

    void save_level(TempVariableLevelManager *level) {
        if (!level)
            return;

        if (level_manager)
            level_manager->save(level);
        else
            level->reset();
    }

    void restore_level(TempVariableLevelManager *level) {
        if (!level)
            return;

        if (level_manager)
            level_manager->restore(level);
        else
            level->reset();
    }

    void pop_level() {
        if (level_manager)
            level_manager = level_manager->parent;
    }

    int cached_selector(int left_id, int right_id) {
        if ((left_id <= 0) || (right_id <= 0))
            return 0;

        int old_var_len;
        int target_left = left_id - 1;

        if (left_id <= left_var_len) {
            TempVariableManagerVars *vars = &left_vars[left_id - 1];
            if (right_id <= vars->var_len)
                return vars->vars[right_id - 1];

            right_id ++;
            old_var_len = vars->var_len;
            vars->var_len = (right_id / 32 + 1) * 32;
            vars->vars = (INTEGER *)realloc(vars->vars, sizeof(INTEGER) * vars->var_len);

            for (int i = old_var_len; i < vars->var_len; i++)
                vars->vars[i] = 0;

            return 0;
        }

        left_id ++;
        right_id ++;

        old_var_len = left_var_len;
        left_var_len = (left_id / 32 + 1) * 32;
        left_vars = (TempVariableManagerVars *)realloc(left_vars, sizeof(TempVariableManagerVars) * left_var_len);
        for (int i = old_var_len; i < left_var_len; i++) {
            if (i == target_left) {
                left_vars[i].var_len = (right_id / 32 + 1) * 32;
                left_vars[i].vars = (INTEGER *)malloc(sizeof(INTEGER) * left_vars[i].var_len);
                memset(left_vars[i].vars, 0, sizeof(INTEGER) * left_vars[i].var_len);
            } else {
                left_vars[i].vars = 0;
                left_vars[i].var_len = 0;
            }
        }
        return 0;
    }

    int is_accesible(int left_id, int right_id) {
        TempVariableLevelManager *level = this->level_manager;
        while (level) {
            if (level->is_defined(left_id, right_id))
                return 1;
            level = level->parent;
        }
        return 0;
    }

    void make_accesible(int left_id, int right_id) {
        if (this->level_manager)
            this->level_manager->cache(left_id, right_id);
    }

    void reset_level() {
        if (this->level_manager)
            this->level_manager->reset();
    }

    // forget everything cached in all the enclosing levels
    void reset_all_levels() {
        TempVariableLevelManager *level = this->level_manager;
        while (level) {
            level->reset();
            level = level->parent;
        }
    }

    void reset_variable(int left_id) {
        TempVariableLevelManager *level = this->level_manager;
        while (level) {
            level->reset_variable(left_id);
            level = level->parent;
        }
    }

    int make_inaccesible(int left_id, int right_id) {
        TempVariableLevelManager *level = this->level_manager;
        while (level) {
            level->undefine(left_id, right_id);
            level = level->parent;
        }
        return 0;
    }

    void cache(int left_id, int right_id, int val) {
        this->left_vars[left_id - 1].vars[right_id - 1] = val;
        this->make_accesible(left_id, right_id);
    }

    int is_cached(int left_id) {
        if ((left_id <= 0) || (left_id > left_var_len))
            return 0;

        if (this->left_vars[left_id - 1].var_len)
            return 1;

        return 0;
    }

    ~TempVariableManager() {
        if (left_vars) {
            for (int i = 0; i < left_var_len; i++)
                free(left_vars[i].vars);
            free(left_vars);
        }
        if (asg_vars)
            free(asg_vars);
        if (temp_vars)
            free(temp_vars);
        if (used_count)
            free(used_count);
    }

    void Reset() {
        pool1.Reset();
        pool2.Reset();
    }

    int GetVar() {
        int var_id = pool1.GetVar();
        this->reserve(var_id);
        return var_id;
    }

    int GetVar2() {
        int var_id = pool2.GetVar();
        this->reserve(var_id);
        return var_id;
    }
};

void Optimizer_GenerateIntermediateCode(struct Optimizer* self, PIFAlizator* P, TempVariableManager* TVM);

static PIFAlizator *PIFOwner = NULL;

struct OptimizerHelper *new_OptimizerHelper() {
    struct OptimizerHelper *self = (struct OptimizerHelper *)malloc(sizeof(struct OptimizerHelper));
    if (!self)
        return NULL;
    self->PIFOwner = 0;
    self->_CLASS = 0;
    self->_MEMBER = 0;
    self->LAST_DEBUG_TRAP = 0;
    self->PIFList = 0;
    self->VDList = 0;
    self->PIF_POSITION = 0;
    self->_DEBUG_INFO_FILENAME = 0;
    self->NO_WARNING_EMPTY = 0;
    self->NO_WARNING_ATTR = 0;
    self->OptimizedPIF = 0;
    self->ParameterList = 0;
    self->CONTINUE_Elements = 0;
    self->BREAK_Elements = 0;
    self->_clean_condition = 0;
    self->CATCH_ELEMENT = 0;
    self->LOCAL_VARIABLES = 0;
    self->JUNK = 0;
    self->has_references = 0;
    self->has_loops = 0;
    self->LAZY = 0;

    return self;
}

void delete_OptimizerHelper(struct OptimizerHelper *self) {
    if (!self)
        return;

    if (self->ParameterList)
        delete self->ParameterList;
    if (self->OptimizedPIF)
        delete self->OptimizedPIF;
    free(self);
}

struct OptimizerHelper *Optimizer_GetHelper(PIFAlizator *P) {
    struct OptimizerHelper *helper = (struct OptimizerHelper *)P->Helper;
    if (!helper) {
        helper = new_OptimizerHelper();
        P->Helper = helper;
    }
    return helper;
}

struct Optimizer *new_Optimizer(PIFAlizator *P, DoubleList *_PIFList, DoubleList *_VDList, const char *Filename, ClassCode *cls, const ClassMember *owner, bool is_unserialized) {
    struct Optimizer *self = (struct Optimizer *)malloc(sizeof(struct Optimizer));
    if (!self)
        return NULL;
    struct OptimizerHelper *helper = Optimizer_GetHelper(P);
    helper->PIFOwner = P;
    helper->PIFList  = _PIFList;
    helper->VDList   = _VDList;

    if (!PIFOwner)
        PIFOwner = P;

    self->CODE                 = 0;
    self->DATA                 = 0;
    self->PARAMS               = 0;
    self->codeCount            = 0;
    self->dataCount            = 0;
    self->paramCount           = 0;
    self->INTERPRETER          = 0;

    helper->CATCH_ELEMENT        = 0;
    helper->_DEBUG_INFO_FILENAME = Filename;
    helper->NO_WARNING_EMPTY     = 0;
    helper->NO_WARNING_ATTR      = 0;
    helper->_clean_condition     = 0;
    helper->_CLASS               = cls;
    helper->_MEMBER              = owner;
    helper->LOCAL_VARIABLES      = helper->VDList->Count();
    helper->PIF_POSITION         = 0;
    helper->BREAK_Elements       = 0;
    helper->CONTINUE_Elements    = 0;

    helper->LAST_DEBUG_TRAP = -1;

    return self;
}

bool Optimizer_TryCheckParameters(OptimizerHelper *helper, OptimizedElement *OE, int p_count, int *minp, int *maxp, ClassMember **target_CM, ClassCode *owner_CC) {
    if (target_CM) {
        *target_CM = 0;
    }
    if (!OE) {
        return true;
    }

    *minp = 0;
    *maxp = 0;

    if (OE->Operator.ID == KEY_NEW) {
        ClassCode *CC       = (ClassCode *)helper->PIFOwner->ClassList->Item(OE->OperandLeft.ID - 1);
        int       param_min = 0;
        int       param_max = 0;
        if ((CC) && (CC->CONSTRUCTOR_MEMBER)) {
            param_min = CC->CONSTRUCTOR_MEMBER->MUST_PARAMETERS_COUNT;
            param_max = CC->CONSTRUCTOR_MEMBER->PARAMETERS_COUNT;
            if (target_CM) {
                *target_CM = CC->CONSTRUCTOR_MEMBER;
            }
        } else {
            return true;
        }

        if ((p_count >= param_min) && (p_count <= param_max)) {
            return true;
        } else {
            *minp = param_min;
            *maxp = param_max;
            return false;
        }
    }

    if ((OE->Operator.ID == KEY_SEL) && (OE->OperandLeft.TYPE == TYPE_VARIABLE) && (OE->OperandLeft.ID == 1)) {
        ClassCode *CC = owner_CC;
        if (!CC) {
            int len = helper->PIFOwner->ClassList->Count();
            CC = (ClassCode *)helper->PIFOwner->ClassList->Item(len - 1);
        }
        if ((CC) && (CC->Members)) {
            int index = CC->HasMember(OE->OperandRight._PARSE_DATA);
            if (index) {
                ClassMember *CM = (ClassMember *)CC->Members->Item(index - 1);
                if (CM) {
                    if (target_CM) {
                        *target_CM = CM;
                    }
                    if ((p_count >= CM->MUST_PARAMETERS_COUNT) && (p_count <= CM->PARAMETERS_COUNT)) {
                        return true;
                    } else {
                        if ((CM->IS_FUNCTION) && (CM->IS_FUNCTION < 2)) {
                            *minp = CM->MUST_PARAMETERS_COUNT;
                            *maxp = CM->PARAMETERS_COUNT;
                            return false;
                        } else {
                            return true;
                        }
                    }
                }
            }
        }
        return true;
    }
    return true;
}

void Optimizer_BuildParameterList(struct Optimizer *self, struct OptimizerHelper *helper, INTEGER START_POS, AnalizerElement *METHOD, TempVariableManager *TVM) {
    AnalizerElement *AE = 0;
    AnsiList *LocalParamList = new AnsiList(false);

    bool prec_is_comma      = false;
    bool parameter_expected = true;
    bool at_least_one       = false;
    int  last = helper->PIF_POSITION - 1;

    int delta = helper->PIF_POSITION - START_POS;

    // not really necessary, but just to be sure ...
    if ((METHOD) && (METHOD->_HASH_DATA)) {
        delta = 0;
    }
    // end here

    int index = 0;
    INTEGER param_line = 0;
    if ((METHOD) && (delta)) {
        METHOD->_INFO_OPTIMIZED = -12;
        METHOD->_HASH_DATA      = new void * [delta + 1];

        ((void **)METHOD->_HASH_DATA) [0] = 0;
    }

    for (INTEGER i = START_POS; i < helper->PIF_POSITION; i++) {
        AE = (AnalizerElement *)helper->PIFList->Item(i);
        param_line = AE->_DEBUG_INFO_LINE;
        bool no_delete = true;
        if ((AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_COMMA) && (!prec_is_comma) && (at_least_one) && (i != last)) {
            prec_is_comma      = true;
            parameter_expected = true;
            no_delete          = false;
        } else
        if ((AE->TYPE == TYPE_VARIABLE) && (parameter_expected)) {
            prec_is_comma      = false;
            parameter_expected = false;
            //============================================//
            // replaced Require(AE) with this because a bug
            // which caused the a++ expresion to be evaluated
            // (foo was not called)
            //============================================//
            if ((METHOD) && (delta)) {
                ((void **)METHOD->_HASH_DATA) [index++] = AE;
            } else {
                Optimizer_Require(self, helper, AE);
            }
            //============================================//
            LocalParamList->Add((void *)AE->ID, DATA_32_BIT);
            TVM->notify_assign(AE->ID, helper->_MEMBER->PARAMETERS_COUNT, helper->LOCAL_VARIABLES);
            TVM->reset_variable(AE->ID);
        } else {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR200, AE->_DEBUG_INFO_LINE, 200, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            no_delete = false;
        }

        if (index) {
            ((void **)METHOD->_HASH_DATA) [index] = 0;
        }

        if ((delta) && (no_delete)) {
            helper->PIFList->Remove(i);
        } else {
            helper->PIFList->Delete(i);
        }
        i--;
        AE = 0;
        helper->PIF_POSITION--;
        at_least_one = true;
        last         = helper->PIF_POSITION - 1;
    }

#ifndef DISABLE_PARAMLIST_REUSE
    // inefficient way to search for similar list
    INTEGER len = helper->ParameterList->Count();
    INTEGER parameters_count = LocalParamList->Count();
    for (INTEGER i = 0; i < len; i ++) {
        AnsiList *parameters = (AnsiList *)helper->ParameterList->Item(i);
        if (parameters->Count() == parameters_count) {
            int same_parameters_list = 1;
            for (INTEGER j = 0; j < parameters_count; j ++) {
                if (parameters->Item(j) != LocalParamList->Item(j)) {
                    same_parameters_list = 0;
                    break;
                }
            }
            if (same_parameters_list) {
                delete LocalParamList;

                // inserez lista de parametri ...
                AnalizerElement *newAE = new AnalizerElement;
                newAE->ID               = i + 1;
                newAE->TYPE             = TYPE_PARAM_LIST;
                newAE->_DEBUG_INFO_LINE = param_line;
                newAE->_INFO_OPTIMIZED  = 1;
                newAE->_HASH_DATA       = 0;
                helper->PIFList->Insert(newAE, helper->PIF_POSITION++, DATA_ANALIZER_ELEMENT);
                return;
            }
        }
    }
#endif

    helper->ParameterList->Add(LocalParamList, DATA_LIST);

    // inserez lista de parametri ...
    AnalizerElement *newAE = new AnalizerElement;
    newAE->ID               = helper->ParameterList->Count();
    newAE->TYPE             = TYPE_PARAM_LIST;
    newAE->_DEBUG_INFO_LINE = param_line;
    newAE->_INFO_OPTIMIZED  = 1;
    newAE->_HASH_DATA       = 0;
    helper->PIFList->Insert(newAE, helper->PIF_POSITION++, DATA_ANALIZER_ELEMENT);
}

static void Optimizer_CopyElementAA(AnalizerElement *SRC, AnalizerElement *DEST) {
    DEST->_DEBUG_INFO_LINE = SRC ? SRC->_DEBUG_INFO_LINE : 0;
    DEST->_INFO_OPTIMIZED  = SRC ? SRC->_INFO_OPTIMIZED : 0;
    DEST->_PARSE_DATA      = SRC ? SRC->_PARSE_DATA.c_str() : NULL_STRING;
    DEST->ID         = SRC ? SRC->ID : 0;
    DEST->TYPE       = SRC ? SRC->TYPE : 0;
    DEST->_HASH_DATA = SRC ? SRC->_HASH_DATA : 0;
}

static void Optimizer_CopyElementAP(AnalizerElement *SRC, PartialAnalizerElement *DEST) {
    DEST->_DEBUG_INFO_LINE = SRC ? SRC->_DEBUG_INFO_LINE : 0;
    DEST->ID   = SRC ? (OPERATOR_ID_TYPE)SRC->ID : 0;
    DEST->TYPE = SRC ? SRC->TYPE : 0;
}

static void Optimizer_CopyElementAS(AnalizerElement *SRC, SHORT_AnalizerElement *DEST) {
    DEST->ID   = SRC ? SRC->ID : 0;
    DEST->TYPE = SRC ? SRC->TYPE : 0;
}

INTEGER Optimizer_Check(OptimizerHelper *helper, AnalizerElement *Target, AnalizerElement *AE) {
    if (!Target) {
        helper->PIFOwner->Errors.Add(new AnsiException(ERR030, AE->_DEBUG_INFO_LINE, 30, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        return 1;
    }
    if ((AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_NEW)) {
        if (Target->TYPE != TYPE_CLASS) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR110, AE->_DEBUG_INFO_LINE, 110, Target->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 1;
        }
        return 0;
    }

    if ((AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_SEL)) {
        if ((Target->TYPE != TYPE_METHOD) && (Target->TYPE != TYPE_VARIABLE)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR130, AE->_DEBUG_INFO_LINE, 130, Target->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 1;
        }
        return 0;
    }

    // a se reveni !
    if ((AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_DLL_CALL)) {
        if ((Target->TYPE != TYPE_METHOD) && (Target->TYPE != TYPE_CLASS) && (Target->TYPE != TYPE_VARIABLE)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR680, AE->_DEBUG_INFO_LINE, 680, Target->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 1;
        }
        return 0;
    }

    if ((AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_INDEX_OPEN)) {
        if ((Target->TYPE != TYPE_PARAM_LIST) && (Target->TYPE != TYPE_VARIABLE)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR290, AE->_DEBUG_INFO_LINE, 290, Target->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 1;
        }
        return 0;
    }

    if ((Target->TYPE != TYPE_VARIABLE) &&
        (Target->TYPE != VARIABLE_UNDEFINED) &&
        (Target->TYPE != VARIABLE_NUMBER) &&
        (Target->TYPE != VARIABLE_STRING) &&
        (Target->TYPE != VARIABLE_CONSTANT)) {
        helper->PIFOwner->Errors.Add(new AnsiException(ERR040, AE->_DEBUG_INFO_LINE, 40, Target->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        return 1;
    }
    return 0;
}

INTEGER Optimizer_GetFirstOperator(DoubleList *LST, INTEGER start, INTEGER end) {
    INTEGER FIRST_OPERATOR = 0xFFFF;
    INTEGER FIRST_POSITION = -1;
    INTEGER PREV_OP = -1;
    // --------------------------------------------------
    // --------------------------------------------------

    INTEGER FIRST_PRIORITY = 0xFFFF;

    for (INTEGER i = start; i < end; i++) {
        AnalizerElement *AE = (AnalizerElement *)LST->Item(i);
        if ((AE->TYPE == TYPE_OPERATOR) && (!AE->_INFO_OPTIMIZED)) {
            INTEGER PRIORITY = GetPriority(AE->ID);
            if ((PRIORITY < FIRST_PRIORITY) ||
                ((PRIORITY == FIRST_PRIORITY) && ((PRIORITY == OPERATOR_LEVEL_8) || ((PRIORITY == KEY_SEL) && (PREV_OP != KEY_SEL))))) {
                FIRST_OPERATOR = AE->ID;
                FIRST_POSITION = i;
                FIRST_PRIORITY = PRIORITY;
            }
            PREV_OP = AE->ID;
        }
    }
    return FIRST_POSITION;
}

// values of AnalizerElement::_INFO_OPTIMIZED for elements that still hold code to be emitted
// (-12 is a method together with its parameters)
#define INFO_TERNARY        ((signed char)-13)  // _HASH_DATA is a TernaryInfo
#define INFO_DEFERRED_CODE  ((signed char)-14)  // _HASH_DATA is a list of instructions

// condition ? when_true : when_false, parsed but not yet emitted
struct TernaryInfo {
    AnalizerElement *condition;
    AnalizerElement *when_true;
    AnalizerElement *when_false;
    // instructions emitted while the branch was parsed (array literals), to be placed inside the branch
    AnsiList        *true_code;
    AnsiList        *false_code;
};

static bool Optimizer_IsJump(OptimizedElement *OE) {
    return (OE->Operator.TYPE == TYPE_OPTIMIZED_KEYWORD) &&
           ((OE->Operator.ID == KEY_OPTIMIZED_IF) || (OE->Operator.ID == KEY_OPTIMIZED_GOTO));
}

// removes the instructions starting at "start", making their jump targets relative to it
static AnsiList *Optimizer_CutCode(struct OptimizerHelper *helper, INTEGER start) {
    INTEGER count = helper->OptimizedPIF->Count();
    if (count <= start)
        return NULL;

    AnsiList *code = new AnsiList(0);
    for (INTEGER i = start; i < count; i++) {
        OptimizedElement *OE = (OptimizedElement *)helper->OptimizedPIF->Remove(start);
        if (Optimizer_IsJump(OE))
            OE->OperandReserved.ID -= start;
        code->Add(OE, DATA_OPTIMIZED_ELEMENT);
    }
    return code;
}

// appends instructions removed by Optimizer_CutCode
static void Optimizer_PasteCode(struct OptimizerHelper *helper, AnsiList *code) {
    if (!code)
        return;

    INTEGER base  = helper->OptimizedPIF->Count();
    INTEGER count = code->Count();
    for (INTEGER i = 0; i < count; i++) {
        OptimizedElement *OE = (OptimizedElement *)code->Item(i);
        if (Optimizer_IsJump(OE))
            OE->OperandReserved.ID += base;
    }
    helper->OptimizedPIF->GetFromList(code);
    delete code;
}

static OptimizedElement *Optimizer_NewJump(INTEGER keyword, unsigned short line) {
    OptimizedElement *OE = new OptimizedElement;
    OE->Operator._DEBUG_INFO_LINE = line;
    OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
    OE->Operator.ID   = keyword;
    MAKE_NULL(OE->OperandLeft);
    MAKE_NULL(OE->OperandRight);
    OE->OperandReserved.ID   = 0;
    OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
    OE->Result_ID = 0;
    return OE;
}

// an assignment of a ?: to a plain variable
static bool Optimizer_IsDirectTernary(OptimizedElement *OE) {
    return (OE) && (OE->Operator.TYPE == TYPE_OPERATOR) && (GetPriority(OE->Operator.ID) == OPERATOR_LEVEL_8) &&
           (OE->OperandRight._INFO_OPTIMIZED == INFO_TERNARY) && (OE->OperandRight._HASH_DATA) &&
           (OE->OperandLeft.TYPE != TYPE_CLASS) && (!OE->OperandLeft._HASH_DATA);
}

// marks an instruction whose result is never read, as for a complete statement
static void Optimizer_IgnoreResult(OptimizedElement *OE) {
    if ((!OE) || (OE->Operator.TYPE != TYPE_OPERATOR))
        return;

    switch (OE->Operator.ID) {
        case KEY_SUM:
        case KEY_DIF:
        case KEY_LES:
        case KEY_LEQ:
        case KEY_GRE:
        case KEY_GEQ:
        case KEY_EQU:
        case KEY_NEQ:
        case KEY_BAN:
        case KEY_BOR:
        case KEY_CND_NULL:
        case KEY_INDEX_OPEN:
        case KEY_AND:
        case KEY_XOR:
        case KEY_OR:
        case KEY_NOT:
        case KEY_COM:
            break;
        default:
            OE->OperandLeft.TYPE = MAY_IGNORE_RESULT;
    }
}

// Emits IF / when_true / GOTO / when_false. "consumer" is the instruction that uses the value (NULL if the
// value is not used): each branch ends with it, taking the value of that branch as right operand. The last
// branch adds "consumer" itself and the others add copies, so the caller must not delete it: the pointers
// kept to it (LAST_OP, LAST_OP_2) stay valid.
static void Optimizer_EmitTernary(struct Optimizer *self, OptimizerHelper *helper, AnalizerElement *Element, OptimizedElement *consumer, bool consumer_returns, bool last_use) {
    TernaryInfo    *T    = (TernaryInfo *)Element->_HASH_DATA;
    unsigned short line  = Element->_DEBUG_INFO_LINE;

    Element->_HASH_DATA      = 0;
    Element->_INFO_OPTIMIZED = 1;

    Optimizer_Require(self, helper, T->condition);

    OptimizedElement *ifOE = Optimizer_NewJump(KEY_OPTIMIZED_IF, line);
    Optimizer_CopyElementAA(T->condition, &ifOE->OperandRight);
    helper->OptimizedPIF->Add(ifOE, DATA_OPTIMIZED_ELEMENT);

    OptimizedElement *gotoOE = 0;
    for (int branch = 0; branch < 2; branch++) {
        AnalizerElement *value = branch ? T->when_false : T->when_true;

        if (branch)
            ifOE->OperandReserved.ID = helper->OptimizedPIF->Count();

        Optimizer_PasteCode(helper, branch ? T->false_code : T->true_code);

        if ((value->_INFO_OPTIMIZED == INFO_TERNARY) && (value->_HASH_DATA)) {
            // chained ?: - hand the value over directly
            Optimizer_EmitTernary(self, helper, value, consumer, consumer_returns, (last_use) && (branch == 1));
        } else {
            if ((!consumer) && (value->_INFO_OPTIMIZED != INFO_DEFERRED_CODE) && (value->_INFO_OPTIMIZED != -12))
                Optimizer_IgnoreResult((OptimizedElement *)value->_HASH_DATA);
            Optimizer_Require(self, helper, value);
            if (consumer) {
                OptimizedElement *OE = consumer;
                if ((!last_use) || (branch != 1)) {
                    OE = new OptimizedElement;
                    Optimizer_CopyElementAA(&consumer->OperandLeft, &OE->OperandLeft);
                    OE->Operator.ID               = consumer->Operator.ID;
                    OE->Operator.TYPE             = consumer->Operator.TYPE;
                    OE->Operator._DEBUG_INFO_LINE = consumer->Operator._DEBUG_INFO_LINE;
                    OE->OperandReserved.ID        = consumer->OperandReserved.ID;
                    OE->OperandReserved.TYPE      = consumer->OperandReserved.TYPE;
                    OE->Result_ID                 = consumer->Result_ID;
                }
                Optimizer_CopyElementAA(value, &OE->OperandRight);
                helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
            }
        }

        // nothing to skip after a return
        if ((!branch) && (!consumer_returns)) {
            gotoOE = Optimizer_NewJump(KEY_OPTIMIZED_GOTO, line);
            helper->OptimizedPIF->Add(gotoOE, DATA_OPTIMIZED_ELEMENT);
        }
    }
    if (gotoOE)
        gotoOE->OperandReserved.ID = helper->OptimizedPIF->Count();

    delete T->condition;
    delete T->when_true;
    delete T->when_false;
    delete T;
}

INTEGER Optimizer_Require(struct Optimizer *self, OptimizerHelper *helper, AnalizerElement *Element) {
    INTEGER          dislocation = 0;
    OptimizedElement *OE         = 0;

    if (Element) {
        //===============================================================//
        if ((Element->_INFO_OPTIMIZED == INFO_DEFERRED_CODE) && (Element->_HASH_DATA)) {
            AnsiList *code = (AnsiList *)Element->_HASH_DATA;
            Element->_HASH_DATA      = 0;
            Element->_INFO_OPTIMIZED = 1;
            dislocation = code->Count();
            Optimizer_PasteCode(helper, code);
            return dislocation;
        }
        if ((Element->_INFO_OPTIMIZED == INFO_TERNARY) && (Element->_HASH_DATA)) {
            // the value is used by a later instruction: put it in a temporary, by reference
            INTEGER start = helper->OptimizedPIF->Count();

            OptimizedElement *by_ref = new OptimizedElement;
            by_ref->Operator._DEBUG_INFO_LINE = Element->_DEBUG_INFO_LINE;
            by_ref->Operator.TYPE = TYPE_OPERATOR;
            by_ref->Operator.ID   = KEY_BY_REF;
            Optimizer_CopyElementAA(Element, &by_ref->OperandLeft);
            by_ref->OperandLeft._HASH_DATA      = 0;
            by_ref->OperandLeft._INFO_OPTIMIZED = 1;
            MAKE_NULL(by_ref->OperandRight);
            MAKE_NULL(by_ref->OperandReserved);

            VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
            VD->USED   = -1;
            VD->nValue = 0;
            VD->BY_REF = 0;
            VD->TYPE   = VARIABLE_NUMBER;
            helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
            by_ref->Result_ID = helper->VDList->Count();

            Optimizer_EmitTernary(self, helper, Element, by_ref, false, true);
            return helper->OptimizedPIF->Count() - start;
        }
        if ((Element->_INFO_OPTIMIZED == (signed char)-12) && (Element->_HASH_DATA)) {
            int index           = 0;
            AnalizerElement *AE = 0;
            do {
                AE = (AnalizerElement *)((void **)Element->_HASH_DATA) [index++];
                if (AE) {
                    dislocation += Optimizer_Require(self, helper, AE);
                    delete AE;
                } else {
                    break;
                }
            } while (true);
            delete[] ((void **)Element->_HASH_DATA);
            Element->_HASH_DATA = 0;
        }
        OE = (OptimizedElement *)Element->_HASH_DATA;
        //===============================================================//
        if (OE) {
            INTEGER          OP_ID   = -1;
            OptimizedElement *ifOE   = 0;
            OptimizedElement *gotoOE = 0;

            if (OE->Operator.TYPE == TYPE_OPERATOR) {
                OP_ID = OE->Operator.ID;
            }

            Element->_HASH_DATA = 0;

            if (Optimizer_IsDirectTernary(OE)) {
                // x = c ? a : b - assign inside each branch
                INTEGER start = helper->OptimizedPIF->Count();
                Optimizer_EmitTernary(self, helper, &OE->OperandRight, OE, false, true);
                return helper->OptimizedPIF->Count() - start;
            }

            dislocation++;
            dislocation += Optimizer_Require(self, helper, &OE->OperandLeft);

            if (OP_ID == KEY_BAN) {
                ifOE = new OptimizedElement;
                ifOE->Operator._DEBUG_INFO_LINE = OE->Operator._DEBUG_INFO_LINE;
                ifOE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
                ifOE->Operator.ID   = KEY_OPTIMIZED_IF;
                MAKE_NULL(ifOE->OperandLeft);
                ifOE->OperandReserved.ID   = 0;
                ifOE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

                Optimizer_CopyElementAA(&OE->OperandLeft, &ifOE->OperandRight);
                ifOE->Result_ID = 0;
                dislocation++;
                helper->OptimizedPIF->Add(ifOE, DATA_OPTIMIZED_ELEMENT);
            } else
            if ((OP_ID == KEY_BOR) || (OP_ID == KEY_CND_NULL)) {
                ifOE = new OptimizedElement;
                ifOE->Operator._DEBUG_INFO_LINE = OE->Operator._DEBUG_INFO_LINE;
                ifOE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
                ifOE->Operator.ID   = KEY_OPTIMIZED_IF;
                MAKE_NULL(ifOE->OperandLeft);
                ifOE->OperandReserved.ID   = helper->OptimizedPIF->Count() + 2;
                ifOE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

                Optimizer_CopyElementAA(&OE->OperandLeft, &ifOE->OperandRight);
                ifOE->Result_ID = 0;

                // setez GOTO-ul
                gotoOE = new OptimizedElement;
                gotoOE->Operator._DEBUG_INFO_LINE = OE->Operator._DEBUG_INFO_LINE;
                gotoOE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
                gotoOE->Operator.ID   = KEY_OPTIMIZED_GOTO;
                MAKE_NULL(gotoOE->OperandLeft);
                MAKE_NULL(gotoOE->OperandRight);
                gotoOE->OperandReserved.ID   = 0;
                gotoOE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

                gotoOE->Result_ID = 0;

                helper->OptimizedPIF->Add(ifOE, DATA_OPTIMIZED_ELEMENT);
                helper->OptimizedPIF->Add(gotoOE, DATA_OPTIMIZED_ELEMENT);
            }

            dislocation += Optimizer_Require(self, helper, &OE->OperandRight);

            if (OP_ID == KEY_BAN) {
                ifOE->OperandReserved.ID = helper->OptimizedPIF->Count() ;
            } else
            if ((OP_ID == KEY_BOR) || (OP_ID == KEY_CND_NULL)) {
                gotoOE->OperandReserved.ID = helper->OptimizedPIF->Count();
            }

            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
        }
    }
    return dislocation;
}

INTEGER Optimizer_OptimizeArray(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM) {
    AnalizerElement *newAE = new AnalizerElement;
    INTEGER code_start = helper->OptimizedPIF->Count();

    AnalizerElement *BASE_AE = (AnalizerElement *)helper->PIFList->Remove(--helper->PIF_POSITION);

    BASE_AE->_INFO_OPTIMIZED = 1;
    INTEGER            result = 0;
    VariableDESCRIPTOR *VD;

    VD         = new VariableDESCRIPTOR;
    VD->USED   = -1;
    VD->nValue = 0;
    VD->BY_REF = 0;
    VD->TYPE   = VARIABLE_NUMBER;
    helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
    INTEGER result_id = helper->VDList->Count();

    VD         = new VariableDESCRIPTOR;
    VD->USED   = -1;
    VD->nValue = 0;
    VD->BY_REF = 0;
    VD->TYPE   = VARIABLE_NUMBER;
    helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
    INTEGER array_id = helper->VDList->Count();

    newAE->ID               = helper->VDList->Count();
    newAE->TYPE             = TYPE_VARIABLE;
    newAE->_DEBUG_INFO_LINE = BASE_AE->_DEBUG_INFO_LINE;
    newAE->_INFO_OPTIMIZED  = 1;
    newAE->_HASH_DATA       = 0;

    INTEGER index = 0;
    helper->_clean_condition = 1;

    OptimizedElement *OE = new OptimizedElement;
    Optimizer_CopyElementAP(BASE_AE, &OE->Operator);
    OE->Operator.ID   = KEY_NEW;
    OE->Operator.TYPE = TYPE_OPERATOR;

    OE->OperandLeft.ID               = STATIC_CLASS_ARRAY;
    OE->OperandLeft.TYPE             = TYPE_CLASS;
    OE->OperandLeft._DEBUG_INFO_LINE = BASE_AE->_DEBUG_INFO_LINE;
    OE->OperandLeft._HASH_DATA       = 0;
    OE->OperandLeft._INFO_OPTIMIZED  = 1;
    MAKE_NULL(OE->OperandReserved);

    OE->Result_ID = array_id;

    Optimizer_CopyElementAA(0, &OE->OperandRight);
    helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

    int iteratii = 0;
    while (1) {
        AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
        INTEGER ae_line = AE ? AE->_DEBUG_INFO_LINE : 0;
        if (!AE) {
            break;
        }
        iteratii++;

        if (AE->TYPE != TYPE_KEYWORD) {
            if ((AE->TYPE != TYPE_OPERATOR) || (AE->ID != KEY_INDEX_CLOSE)) {
                Optimizer_OptimizeExpression(self, helper, TVM, KEY_COMMA, TYPE_OPERATOR, 0, 1, KEY_INDEX_CLOSE);
                AnalizerElement *RES     = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);
                AnalizerElement *RES_KEY = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
                if ((RES_KEY) && (RES_KEY->TYPE == TYPE_OPERATOR) && ((RES_KEY->ID == KEY_ARR_KEY) || (RES_KEY->ID == KEY_CND_2))) {
                    helper->PIFList->Delete(helper->PIF_POSITION);
                    Optimizer_OptimizeExpression(self, helper, TVM, KEY_COMMA, TYPE_OPERATOR, 0, 1, KEY_INDEX_CLOSE);
                    RES_KEY = RES;
                    RES     = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);
                    // [key => ] has no value, the key must not be consumed twice
                    if (RES == RES_KEY)
                        RES = 0;
                } else
                    RES_KEY = 0;
                INTEGER _id     = 0;
                INTEGER _KEY_id = 0;

                if ((RES_KEY) && (RES_KEY->TYPE != TYPE_VARIABLE))
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR1260, ae_line, 1260, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);

                if ((!RES) || (RES->TYPE != TYPE_VARIABLE)) {
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR1100, ae_line, 1100, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                } else {
                    _id = RES->ID;
                    helper->PIFList->Delete(helper->PIF_POSITION - 1);
                    helper->PIF_POSITION--;

                    if (RES_KEY) {
                        _KEY_id = RES_KEY->ID;
                        helper->PIFList->Delete(helper->PIF_POSITION - 1);
                        helper->PIF_POSITION--;
                    }
                }

                OptimizedElement *OE = new OptimizedElement;
                Optimizer_CopyElementAP(BASE_AE, &OE->Operator);
                MAKE_NULL(OE->OperandReserved);

                OE->OperandLeft.ID               = array_id;
                OE->OperandLeft.TYPE             = TYPE_VARIABLE;
                OE->OperandLeft._DEBUG_INFO_LINE = BASE_AE->_DEBUG_INFO_LINE;
                OE->OperandLeft._HASH_DATA       = 0;
                OE->OperandLeft._INFO_OPTIMIZED  = 1;

                result = _id;

                VariableDESCRIPTOR *VD = 0;
                INTEGER            result_index;

                if (_KEY_id) {
                    result_index = _KEY_id;
                } else {
                    VD         = new VariableDESCRIPTOR;
                    VD->USED   = -1;
                    VD->nValue = index;
                    VD->value  = index;
                    VD->BY_REF = 0;
                    VD->TYPE   = VARIABLE_NUMBER;
                    helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
                    result_index = helper->VDList->Count();
                }
                index++;

                OE->OperandRight.ID               = result_index;
                OE->OperandRight.TYPE             = TYPE_VARIABLE;
                OE->OperandRight._DEBUG_INFO_LINE = BASE_AE->_DEBUG_INFO_LINE;
                OE->OperandRight._HASH_DATA       = 0;
                OE->OperandRight._INFO_OPTIMIZED  = 1;

                OE->Result_ID = result_id;
                helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

                OE = new OptimizedElement;
                Optimizer_CopyElementAP(BASE_AE, &OE->Operator);
                MAKE_NULL(OE->OperandReserved);
                OE->Operator.ID = KEY_BY_REF;

                OE->OperandLeft.ID               = result_id;
                OE->OperandLeft.TYPE             = TYPE_VARIABLE;
                OE->OperandLeft._DEBUG_INFO_LINE = BASE_AE->_DEBUG_INFO_LINE;
                OE->OperandLeft._HASH_DATA       = 0;
                OE->OperandLeft._INFO_OPTIMIZED  = 1;

                OE->OperandRight.ID               = result;
                OE->OperandRight.TYPE             = TYPE_VARIABLE;
                OE->OperandRight._DEBUG_INFO_LINE = BASE_AE->_DEBUG_INFO_LINE;
                OE->OperandRight._HASH_DATA       = 0;
                OE->OperandRight._INFO_OPTIMIZED  = 1;

                VD         = new VariableDESCRIPTOR;
                VD->USED   = -1;
                VD->nValue = 0;
                VD->BY_REF = 0;
                VD->TYPE   = VARIABLE_NUMBER;
                helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
                INTEGER container_id = helper->VDList->Count();

                OE->Result_ID = container_id;
                helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
            } else {
                helper->PIFList->Delete(helper->PIF_POSITION--);
                break;
            }
        } else {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR1100, ae_line, 1100, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            break;
        }
    }
    if ((helper->_clean_condition) && (iteratii != 1)) {
        helper->PIFOwner->Errors.Add(new AnsiException(ERR1100, BASE_AE ? BASE_AE->_DEBUG_INFO_LINE : 0, 1100, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
    }
    if (helper->LAZY > 0) {
        AnsiList *code = Optimizer_CutCode(helper, code_start);
        if (code) {
            newAE->_INFO_OPTIMIZED = INFO_DEFERRED_CODE;
            newAE->_HASH_DATA      = code;
        }
    }
    helper->PIFList->Insert(newAE, ++helper->PIF_POSITION, DATA_ANALIZER_ELEMENT);
    if (BASE_AE) {
        delete BASE_AE;
    }
    return 0;
}

static int Optimizer_TernaryError(struct OptimizerHelper *helper, INTEGER line) {
    helper->PIFOwner->Errors.Add(new AnsiException(ERR490, line, 490, "?:", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
    return -1;
}

// turns the operators found between START_POSITION and PIF_POSITION into instructions, by priority
static int Optimizer_Reduce(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM, INTEGER START_POSITION, INTEGER IS_PARAM_LIST, AnalizerElement *MARKER, INTEGER LAST_LINE, OptimizedElement *&LAST_OP, OptimizedElement *&LAST_OP_2, INTEGER &NO_JUNK) {
    AnalizerElement *AE = 0;
    int             minp, maxp;
    ClassMember     *targetCM = 0;

    INTEGER FIRST_OPERATOR;
    do {
        FIRST_OPERATOR = Optimizer_GetFirstOperator(helper->PIFList, START_POSITION, helper->PIF_POSITION);
        if (FIRST_OPERATOR == -1) {
            break;
        }

        AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR);
        INTEGER OP_TYPE = GetOperatorType(AE->ID);
        AE->_INFO_OPTIMIZED = 1;
        INTEGER AE_ID = AE->ID;

        if ((OP_TYPE == OPERATOR_BINARY) || (OP_TYPE == OPERATOR_SELECTOR)) {
            AnalizerElement *Left  = (AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR - 1);
            AnalizerElement *Right = (AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR + 1);
            AnalizerElement *Parameter = (AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR + 2);

            if ((AE_ID == KEY_P_OPEN) || (AE_ID == KEY_P_CLOSE) || (Right == MARKER) || (FIRST_OPERATOR <= START_POSITION)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR490, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 490, AE ? AE->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }

#ifndef SKIP_BUILTIN_OPTIMIZATIONS
            if ((AE_ID == KEY_DLL_CALL) && (Left) && (Right) && (Left->TYPE == TYPE_CLASS) && (Left->ID > 0)) {
                // check if inline
                ClassCode *CC = (ClassCode *)helper->PIFOwner->ClassList->Item(Left->ID - 1);
                if (CC) {
                    char *static_name = helper->PIFOwner->GeneralMembers->Item(Right->ID - 1);
                    ClassMember *CM;
                    if (CC->CanBeRunStatic(static_name, &CM)) {
                        helper->PIFOwner->OptimizeMember(CM);
                        if ((CM->OPTIMIZER) && ((CM->ACCESS == ACCESS_PUBLIC) || (CM->Defined_In == helper->_CLASS))){
                            const char *remotename = NULL;
                            int can_inline = Optimizer_CanInline((struct Optimizer *)CM->OPTIMIZER, CM, &remotename);
                            if (can_inline) {
                                Left->ID = STATIC_CLASS_DLL;
                                Right->ID = can_inline;
                                if (remotename)
                                    Right->_PARSE_DATA = remotename;
                            }
                        }
                    }
                }
            }
#endif

            if ((Optimizer_Check(helper, Left, AE)) || (Optimizer_Check(helper, Right, AE))) {
                continue;
            }

            if ((Left->_INFO_OPTIMIZED == INFO_TERNARY) && (GetPriority(AE_ID) == OPERATOR_LEVEL_8))
                Optimizer_TernaryError(helper, AE->_DEBUG_INFO_LINE);

            // or, and and null comparator are evaluated partially
            // this is important because the optimizer will consider that a variable is accesible and set
            // but in a condition like (1) || (this.member), this.member will never be evaluated and
            // subsequent calls to this.member will return null
            if ((AE_ID == KEY_BOR) || (AE_ID == KEY_BAN) || (AE_ID == KEY_CND_NULL))
                TVM->reset_level();
            else
            if (((AE_ID == KEY_ASG) || (AE_ID == KEY_BY_REF)) && (Left)) {
                TVM->notify_assign(Left->ID, helper->_MEMBER->PARAMETERS_COUNT, helper->LOCAL_VARIABLES);
                TVM->reset_variable(Left->ID);
                if ((Left->ID == 1) && ((AE_ID == KEY_BY_REF) || (!helper->PIFOwner->ASG_OVERLOADED) || (!helper->_CLASS->HasMember(ASG))))
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR763, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 763, Right ? Right->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }

            int tmp_index;
            int idx = FIRST_OPERATOR - 1;
            if ((AE_ID == KEY_SEL) || (AE_ID == KEY_DLL_CALL) || (AE_ID == KEY_INDEX_OPEN)) {
                helper->has_references = 1;
                if (AE_ID != KEY_INDEX_OPEN)
                    NO_JUNK = 1;
            }
            if ((IS_PARAM_LIST) && (AE_ID == KEY_DLL_CALL))
                goto nooptimizations;

            if (((AE_ID == KEY_SEL) || (AE_ID == KEY_DLL_CALL)) && (Parameter) && (Parameter->TYPE == TYPE_PARAM_LIST)) {
                tmp_index = TVM->GetVar();
                // if (AE_ID == KEY_DLL_CALL)
                //     TVM->reset_level();
            } else
            if ((AE_ID == KEY_SEL) && (LAST_OP) && (LAST_OP->Operator.ID == KEY_SEL) && (LAST_OP->Result_ID == Left->ID) && 
                (LAST_OP->Result_ID > helper->LOCAL_VARIABLES) && (LAST_OP->OperandReserved.TYPE != TYPE_PARAM_LIST) &&
                ((!Parameter) || ((Parameter->TYPE != TYPE_OPERATOR) || 
                ((Parameter->ID != KEY_ASG) && (Parameter->ID != KEY_BY_REF)))) && 
                (Right) && (Right->_INFO_OPTIMIZED != 2) && (!TVM->is_accesible(LAST_OP->OperandLeft.ID, LAST_OP->OperandRight.ID)) &&
                (!TVM->is_cached(LAST_OP->Result_ID)) && (!TVM->is_cached(LAST_OP->OperandLeft.ID))) {
                // optimization for: a.b.c. Reuse result variable.
                // note that it will not work for optimized values
                // ensure that next is not an assignment (crashes with set/properties)
                tmp_index = LAST_OP->Result_ID;
            } else
            if ((AE_ID == KEY_SEL) && (Right) && (Right->ID > 0) && (Right->_INFO_OPTIMIZED != 2) && ((!Parameter) || ((Parameter->TYPE != TYPE_OPERATOR) || ((Parameter->TYPE != TYPE_PARAM_LIST) && (Parameter->ID != KEY_ASG) && (Parameter->ID != KEY_BY_REF))))) {
                tmp_index = TVM->GetVar2();
            } else
            if ((AE_ID == KEY_SEL) && (Left) && (Left->ID >= 1) && (Right) && (Right->ID > 0) && (Right->_INFO_OPTIMIZED == 2) && ((!Parameter) || (Parameter->TYPE != TYPE_PARAM_LIST))) {
                // properties cannot be optimized (can change value between access points)
                if (helper->PIFOwner->isNonOptimizable(Right->ID))
                    goto nooptimizations;

                tmp_index = TVM->cached_selector(Left->ID, Right->ID);
                if (!tmp_index) {
                    VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
                    VD->BY_REF = 0;
                    VD->value  = NULL_STRING;
                    VD->nValue = 0;
                    VD->USED   = -2;

                    VD->TYPE = VARIABLE_NUMBER;
                    //}
                    helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
                    tmp_index = helper->VDList->Count();
                    TVM->cache(Left->ID, Right->ID, tmp_index);
                } else
                if (!TVM->is_reserved(Left->ID)) {
                    int not_assignment = 1;
                    if ((Parameter) && (Parameter->TYPE == TYPE_OPERATOR)) {
                        switch (Parameter->ID) {
                            case KEY_ASG:
                            case KEY_BY_REF:
                            case KEY_INC:
                            case KEY_DEC:
                            case KEY_ADI:
                            case KEY_ADV:
                            case KEY_ARE:
                            case KEY_AMU:
                            case KEY_AAN:
                            case KEY_AXO:
                            case KEY_AOR:
                            case KEY_ASL:
                            case KEY_ASR:
                                not_assignment = 0;
                                TVM->make_inaccesible(Left->ID, Right->ID);
                                break;
                        }
                    }
                    if ((not_assignment) && (LAST_OP) && (LAST_OP->Operator.TYPE == TYPE_OPERATOR)) {
                        switch (LAST_OP->Operator.ID) {
                            case KEY_INC_LEFT:
                            case KEY_DEC_LEFT:
                                not_assignment = 0;
                                TVM->make_inaccesible(Left->ID, Right->ID);
                                break;
                        }
                    }
                    if (not_assignment) {
                        if (TVM->is_accesible(Left->ID, Right->ID)) {
                            TVM->notify_usage(tmp_index);
                            // already accessed
                            AnalizerElement *newAE = new AnalizerElement;
                            newAE->ID               = tmp_index;
                            newAE->TYPE             = TYPE_VARIABLE;
                            newAE->_DEBUG_INFO_LINE = AE->_DEBUG_INFO_LINE;
                            newAE->_INFO_OPTIMIZED  = 1;
                            newAE->_HASH_DATA       = 0;

                            helper->PIFList->Delete(idx);
                            helper->PIFList->Delete(idx);
                            helper->PIFList->Delete(idx);

                            helper->PIFList->Insert(newAE, idx, DATA_ANALIZER_ELEMENT);
                            helper->PIF_POSITION -= 2;

                            LAST_OP = NULL;
                            LAST_OP_2 = NULL;
                            continue;
                        } else
                            TVM->make_accesible(Left->ID, Right->ID);
                    }
                }
            } else {
nooptimizations:
                VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
                VD->BY_REF = 0;
                VD->value  = NULL_STRING;
                VD->nValue = 0;
                VD->USED   = -2;

                VD->TYPE = VARIABLE_NUMBER;
                //}
                helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
                tmp_index = helper->VDList->Count();
                // tmp_index = TVM->GetVar2();
            }

            AnalizerElement *newAE = new AnalizerElement;
            newAE->ID               = tmp_index;
            newAE->TYPE             = TYPE_VARIABLE;
            newAE->_DEBUG_INFO_LINE = AE->_DEBUG_INFO_LINE;
            newAE->_INFO_OPTIMIZED  = 1;
            newAE->_HASH_DATA       = 0;

            OptimizedElement *OE = new OptimizedElement;
            newAE->_HASH_DATA = OE;

            OE->Result_ID = newAE->ID;

            // remove LEFT operator RIGHT
            AnalizerElement *a1 = (AnalizerElement *)helper->PIFList->Remove(idx);
            AnalizerElement *a2 = (AnalizerElement *)helper->PIFList->Remove(idx);
            AnalizerElement *a3 = (AnalizerElement *)helper->PIFList->Remove(idx);

            Optimizer_CopyElementAA((AnalizerElement *)a1, &OE->OperandLeft);
            Optimizer_CopyElementAP((AnalizerElement *)a2, &OE->Operator);
            Optimizer_CopyElementAA((AnalizerElement *)a3, &OE->OperandRight);
            delete a1;
            delete a2;
            delete a3;
            helper->PIFList->Insert(newAE, idx, DATA_ANALIZER_ELEMENT);

            helper->PIF_POSITION -= 2;
            LAST_OP_2 = LAST_OP;
            LAST_OP = OE;

            if (AE_ID == KEY_DLL_CALL) {
                if ((Parameter) && (Parameter->TYPE == TYPE_PARAM_LIST)) {
                    if ((OE->OperandLeft.ID != STATIC_CLASS_DLL) &&
                        (OE->OperandLeft.ID != STATIC_CLASS_DELEGATE)) {
                        if (OE->OperandLeft.TYPE == TYPE_CLASS) {
                            char *static_name = helper->PIFOwner->GeneralMembers->Item(OE->OperandRight.ID - 1);
                            if (!((ClassCode *)helper->PIFOwner->ClassList->Item(OE->OperandLeft.ID - 1))->CanBeRunStatic(static_name)) {
                                AE = 0;
                                helper->PIFOwner->Errors.Add(new AnsiException(ERR950, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 950, static_name, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                            }
                        } else {
                            AE = 0;
                            helper->PIFOwner->Errors.Add(new AnsiException(ERR1220, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 1220, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                        }
                    }
                    Optimizer_CopyElementAS(Parameter, &OE->OperandReserved);
                    helper->PIF_POSITION--;
                    helper->PIFList->Delete(FIRST_OPERATOR);
                } else {
                    AE = 0;
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR680, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 680, (AE ? AE->_PARSE_DATA.c_str() : ""), helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                }
            } else
            if ((AE_ID == KEY_SEL) && (Parameter)) {
                if (Parameter->TYPE == TYPE_PARAM_LIST) {
                    AnsiList    *pc = (AnsiList *)helper->ParameterList->Item(Parameter->ID - 1);
                    if (!Optimizer_TryCheckParameters(helper, OE, pc ? pc->Count() : 0, &minp, &maxp, &targetCM, helper->_CLASS)) {
                        helper->_CLASS->BuildParameterError(helper->PIFOwner, OE->Operator._DEBUG_INFO_LINE, pc->Count(), targetCM, NULL, 0);
                    }
                    Optimizer_CopyElementAS(Parameter, &OE->OperandReserved);
                    helper->PIF_POSITION--;
                    helper->PIFList->Delete(FIRST_OPERATOR);
                } else
                if ((Parameter->TYPE == TYPE_OPERATOR) && ((Parameter->ID == KEY_ASG) || (Parameter->ID == KEY_BY_REF))) {
                    MAKE_NULL(OE->OperandReserved);
                    if (FIRST_OPERATOR < helper->PIF_POSITION) {
                        OE->OperandReserved.TYPE = -1;
                    }
                } else {
                    MAKE_NULL(OE->OperandReserved);
                }
            } else {
                MAKE_NULL(OE->OperandReserved);
            }
        } else
        if ((OP_TYPE == OPERATOR_UNARY) || (OP_TYPE == OPERATOR_UNARY_LEFT)) {
            AnalizerElement *Target = (AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR + (OP_TYPE == OPERATOR_UNARY ? 1 : -1));
            AnalizerElement *Parameter = (OP_TYPE == OPERATOR_UNARY) ? (AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR + 2) : 0;

            if (((OP_TYPE == OPERATOR_UNARY) && (Target == MARKER)) || ((OP_TYPE == OPERATOR_UNARY_LEFT) && (FIRST_OPERATOR <= START_POSITION)))
                helper->PIFOwner->Errors.Add(new AnsiException(ERR490, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 490, AE ? AE->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);

            if (Optimizer_Check(helper, Target, AE)) {
                return -1;
            }

            if ((Target->_INFO_OPTIMIZED == INFO_TERNARY) && ((AE_ID == KEY_INC) || (AE_ID == KEY_DEC) || (AE_ID == KEY_INC_LEFT) || (AE_ID == KEY_DEC_LEFT)))
                Optimizer_TernaryError(helper, AE->_DEBUG_INFO_LINE);

            // int tmp_index = TVM->GetVar2();

            VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
            VD->BY_REF = 0;
            VD->value  = NULL_STRING;
            VD->nValue = 0;
            VD->USED   = -2;

            VD->TYPE = VARIABLE_NUMBER;

            helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
            int tmp_index = helper->VDList->Count();
            //}

            AnalizerElement *newAE = new AnalizerElement;
            newAE->ID               = tmp_index;
            newAE->TYPE             = TYPE_VARIABLE;
            newAE->_DEBUG_INFO_LINE = Target->_DEBUG_INFO_LINE;
            newAE->_INFO_OPTIMIZED  = 1;

            OptimizedElement *OE = new OptimizedElement;
            newAE->_HASH_DATA = OE;

            OE->Result_ID = newAE->ID;

            Optimizer_CopyElementAP((AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR), &OE->Operator);
            helper->PIFList->Delete(FIRST_OPERATOR);

            Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(FIRST_OPERATOR - (OP_TYPE == OPERATOR_UNARY ? 0 : 1)), &OE->OperandLeft);
            helper->PIFList->Delete(FIRST_OPERATOR - (OP_TYPE == OPERATOR_UNARY ? 0 : 1));

            helper->PIFList->Insert(newAE, FIRST_OPERATOR - (OP_TYPE == OPERATOR_UNARY ? 0 : 1), DATA_ANALIZER_ELEMENT);
            helper->PIF_POSITION--;

            LAST_OP_2 = LAST_OP;
            LAST_OP = OE;

            if ((AE_ID == KEY_NEW) && (Parameter) && (Parameter->TYPE == TYPE_PARAM_LIST)) {
                Optimizer_CopyElementAS(Parameter, &OE->OperandReserved);
                helper->PIF_POSITION--;
                helper->PIFList->Delete(FIRST_OPERATOR + 1);

                AnsiList *pc = (AnsiList *)helper->ParameterList->Item(OE->OperandReserved.ID - 1);
                if (!Optimizer_TryCheckParameters(helper, OE, pc ? pc->Count() : 0, &minp, &maxp, &targetCM)) {
                    helper->_CLASS->BuildParameterError(helper->PIFOwner, OE->Operator._DEBUG_INFO_LINE, pc->Count(), targetCM, NULL, 0);
                }
            } else {
                MAKE_NULL(OE->OperandReserved);
            }

            Optimizer_CopyElementAA(0, &OE->OperandRight);
        } else
        if ((OP_TYPE == KEY_COMMA) && (IS_PARAM_LIST)) {
            // am lista de parametri ...
            LAST_OP = NULL;
            LAST_OP_2 = NULL;
        }
    } while (FIRST_OPERATOR > -1);
    return 0;
}

static bool Optimizer_EndsTernaryCondition(AnalizerElement *AE) {
    if ((AE->TYPE != TYPE_OPERATOR) || (AE->_INFO_OPTIMIZED))
        return false;
    return (AE->ID == KEY_COMMA) || (GetPriority(AE->ID) == OPERATOR_LEVEL_8);
}

// condition ? when_true : when_false. PIF_POSITION is just after the '?', and START_POSITION is where the
// enclosing expression begins. On success the whole construct is replaced by one element.
static int Optimizer_OptimizeTernary(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM, INTEGER ID, INTEGER TYPE, INTEGER FLAGS, INTEGER START_POSITION) {
    INTEGER         question = helper->PIF_POSITION - 1;
    AnalizerElement *Q       = (AnalizerElement *)helper->PIFList->Item(question);
    INTEGER         line     = Q->_DEBUG_INFO_LINE;

    // the condition is everything back to the last assignment or comma
    INTEGER condition = question;
    while ((condition > START_POSITION) && (!Optimizer_EndsTernaryCondition((AnalizerElement *)helper->PIFList->Item(condition - 1))))
        condition--;
    if (condition == question)
        return Optimizer_TernaryError(helper, line);

    TempVariableLevelManager saved_level;
    TVM->save_level(&saved_level);

    OptimizedElement *LAST_OP   = NULL;
    OptimizedElement *LAST_OP_2 = NULL;
    INTEGER          NO_JUNK    = 0;
    helper->PIF_POSITION = question;
    if (Optimizer_Reduce(self, helper, TVM, condition, 0, NULL, line, LAST_OP, LAST_OP_2, NO_JUNK))
        return -1;
    if (helper->PIF_POSITION != condition + 1)
        return Optimizer_TernaryError(helper, line);
    helper->PIFList->Delete(helper->PIF_POSITION);

    char     clean_condition = helper->_clean_condition;
    AnsiList *true_code      = NULL;
    AnsiList *false_code     = NULL;
    // whatever a branch reads or assigns cannot be relied on outside of it
    {
        TempVariableLevelManager level;
        TVM->push_level(&level);
        INTEGER code_start = helper->OptimizedPIF->Count();
        int     result     = Optimizer_OptimizeExpression(self, helper, TVM, KEY_CND_2, TYPE_OPERATOR, 0, 0);
        TVM->pop_level();
        if (result == -1)
            return -1;
        true_code = Optimizer_CutCode(helper, code_start);
    }
    if (helper->PIF_POSITION != condition + 2)
        return Optimizer_TernaryError(helper, line);
    {
        TempVariableLevelManager level;
        TVM->push_level(&level);
        INTEGER code_start = helper->OptimizedPIF->Count();
        // the last branch runs up to wherever the enclosing expression ends
        bool    new_line_ends = (!FLAGS) && (TYPE == TYPE_SEPARATOR) && (ID == KEY_SEP);
        int     result        = Optimizer_OptimizeExpression(self, helper, TVM,
                                    ((new_line_ends) || (TYPE == TYPE_OPERATOR)) ? ID : KEY_COMMA,
                                    ((new_line_ends) || (TYPE == TYPE_OPERATOR)) ? TYPE : TYPE_OPERATOR,
                                    0, 0, 0, NULL, 0, 1);
        TVM->pop_level();
        if (result == -1)
            return -1;
        false_code = Optimizer_CutCode(helper, code_start);
    }
    if (helper->PIF_POSITION != condition + 3)
        return Optimizer_TernaryError(helper, line);

    TVM->restore_level(&saved_level);
    TVM->reset_level();
    helper->_clean_condition = clean_condition;

    TernaryInfo *T = new TernaryInfo;
    T->condition  = (AnalizerElement *)helper->PIFList->Remove(condition);
    T->when_true  = (AnalizerElement *)helper->PIFList->Remove(condition);
    T->when_false = (AnalizerElement *)helper->PIFList->Remove(condition);
    T->true_code  = true_code;
    T->false_code = false_code;

    // only used if the value cannot be handed over directly
    VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
    VD->BY_REF = 0;
    VD->value  = NULL_STRING;
    VD->nValue = 0;
    VD->USED   = -2;
    VD->TYPE   = VARIABLE_NUMBER;
    helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);

    AnalizerElement *newAE = new AnalizerElement;
    newAE->ID               = helper->VDList->Count();
    newAE->TYPE             = TYPE_VARIABLE;
    newAE->_DEBUG_INFO_LINE = line;
    newAE->_INFO_OPTIMIZED  = INFO_TERNARY;
    newAE->_HASH_DATA       = T;
    helper->PIFList->Insert(newAE, condition, DATA_ANALIZER_ELEMENT);
    helper->PIF_POSITION = condition + 1;
    return 0;
}

// keeps helper->LAZY raised from a ||, && or ?? up to the end of its right operand
struct LazyOperand {
    struct OptimizerHelper *helper;
    bool active;

    LazyOperand(struct OptimizerHelper *h) : helper(h), active(false) { }

    void Set(bool value) {
        if (value != active) {
            active = value;
            helper->LAZY += value ? 1 : -1;
        }
    }

    ~LazyOperand() {
        Set(false);
    }
};

INTEGER Optimizer_OptimizeExpression(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM, INTEGER ID, INTEGER TYPE, INTEGER IS_PARAM_LIST, INTEGER FIRST_CALL, INTEGER FLAGS, AnalizerElement *PREC_METHOD, signed char may_skip_result, signed char OPEN_END) {
    INTEGER         result         = 0;
    INTEGER         START_POSITION = helper->PIF_POSITION;
    INTEGER         PREC_TYPE      = -1;
    INTEGER         PREC_ID        = -1;
    INTEGER         VALID          = 0;
    AnalizerElement *AE            = 0;
    AnalizerElement *PREC_AE       = 0;
    INTEGER         ITERATII       = 0;
    INTEGER         LAST_LINE      = -1;
    INTEGER         PREC_PREC_TYPE = -1;
    INTEGER         PREC_PREC_ID   = -1;
    AnalizerElement *MARKER        = 0;
    OptimizedElement *LAST_OP_2    = NULL;
    OptimizedElement *LAST_OP      = NULL;
    INTEGER         NO_JUNK        = 0;
    LazyOperand     lazy(helper);

#ifdef OPTIONAL_SEPARATOR
    INTEGER         VALID_EXPR     = 1;
#endif
    helper->_clean_condition = 0;
    INTEGER start = helper->PIF_POSITION;
    char is_array   = (FLAGS == KEY_INDEX_CLOSE) ? 1 : 0;
    char is_for_exp = (FLAGS == KEY_COMMA) ? 1 : 0;

    while (helper->PIF_POSITION < helper->PIFList->Count()) {
        AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION++);
        if (!AE)
            continue;
#ifdef OPTIONAL_SEPARATOR
        if (!helper->PIFOwner->STRICT_MODE) {
            if ((!FLAGS) && (TYPE == TYPE_SEPARATOR) && (ID == KEY_SEP)) {
                if ((PREC_AE) && (AE->TYPE != TYPE_SEPARATOR)) {
                    if ((LAST_LINE >= 0) && (LAST_LINE != AE->_DEBUG_INFO_LINE)) {
                        // line changed
                        if (PREC_AE->TYPE == TYPE_OPERATOR) {
                            int loop_exit = 0;
                            switch (GetOperatorType(PREC_AE->ID)) {
                                case OPERATOR_BINARY:
                                    if (AE->TYPE == TYPE_OPERATOR) {
                                        int type = GetOperatorType(AE->ID);
                                        if (type != OPERATOR_UNARY) {
                                            VALID_EXPR = 0;
                                            loop_exit = 1;
                                        }
                                    }
                                    break;
                                case OPERATOR_UNARY:
                                case OPERATOR_UNARY_LEFT:
                                    loop_exit = 1;
                                    break;
                                case OPERATOR_RESOLUTION:
                                    break;
                            }
                            if (loop_exit)
                                break;
                        } else
                        if (AE->TYPE != TYPE_OPERATOR)
                            break;
                    }
                }
            }
        }
#endif
        LAST_LINE = AE->_DEBUG_INFO_LINE;

        if (OPEN_END) {
            if ((AE->TYPE == TYPE_SEPARATOR) || (AE->TYPE == TYPE_KEYWORD) || ((AE->ID == ID) && (AE->TYPE == TYPE)) ||
                ((AE->TYPE == TYPE_OPERATOR) && ((AE->ID == KEY_COMMA) || (AE->ID == KEY_P_CLOSE) || (AE->ID == KEY_INDEX_CLOSE) ||
                                                 (AE->ID == KEY_CND_2) || (AE->ID == KEY_ARR_KEY)))) {
                helper->PIF_POSITION--;
                MARKER = AE;
                AE     = 0;
                VALID  = 1;
                break;
            }
        }

        if (is_array) {
            if (AE->TYPE == TYPE_OPERATOR) {
                if (AE->ID == KEY_INDEX_CLOSE) {
                    AE = 0;
                    if (ITERATII) {
                        VALID = 1;
                    }
                    helper->PIF_POSITION--;
                    break;
                } else
                if ((AE->ID == KEY_ARR_KEY) || (AE->ID == KEY_CND_2)) {
                    helper->_clean_condition = 1;
                    helper->PIF_POSITION--;
                    MARKER = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
                    AE     = 0;
                    VALID  = 1;
                    break;
                }
            }
        }

        if ((AE->ID == ID) && (AE->TYPE == TYPE)) {
            helper->_clean_condition = 1;
            helper->PIFList->Delete(--helper->PIF_POSITION);
            MARKER = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
            AE     = 0;
            VALID  = 1;
            break;
        }
        // a comma with nothing before it (return ,; echo ,; if (,)) would be used as an operand
        if ((!ITERATII) && (!IS_PARAM_LIST) && (!is_array) && (!is_for_exp) && (AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_COMMA))
            helper->PIFOwner->Errors.Add(new AnsiException(ERR030, AE->_DEBUG_INFO_LINE, 30, ",", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        ITERATII++;

        if (((AE->TYPE == TYPE_OPERATOR) && (AE->ID == KEY_ASG)) && ((TYPE == TYPE_OPERATOR) && ((ID == KEY_P_CLOSE) || (ID == KEY_INDEX_CLOSE)))) {
            if (!helper->NO_WARNING_ATTR) {
                helper->PIFOwner->Warning(WRN10001, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 10001, "", helper->_DEBUG_INFO_FILENAME);
            }
        }

        if (((AE->TYPE == TYPE_SEPARATOR) && (AE->ID == KEY_SEP)) || (AE->TYPE == TYPE_KEYWORD)) {
            if (!VALID) {
                if (is_for_exp) {
                    helper->_clean_condition = 1;
                    helper->PIFList->Delete(--helper->PIF_POSITION);
                    AE     = 0;
                    VALID  = 1;
                    result = -KEY_COMMA;
                }
            }
            break;
        }

        if (AE->TYPE == TYPE_OPERATOR) {
            if ((AE->ID == KEY_BOR) || (AE->ID == KEY_BAN) || (AE->ID == KEY_CND_NULL))
                lazy.Set(true);
            else
            if (Optimizer_EndsTernaryCondition(AE))
                lazy.Set(false);

            if (AE->ID == KEY_CND_1) {
                lazy.Set(false);
                if (Optimizer_OptimizeTernary(self, helper, TVM, ID, TYPE, FLAGS, START_POSITION))
                    return -1;
                PREC_AE        = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);
                PREC_PREC_TYPE = PREC_TYPE;
                PREC_PREC_ID   = PREC_ID;
                PREC_TYPE      = PREC_AE->TYPE;
                PREC_ID        = PREC_AE->ID;
                LAST_OP        = NULL;
                LAST_OP_2      = NULL;
                continue;
            } else
            if (AE->ID == KEY_P_OPEN) {
                PUSH_CHAR(helper->_clean_condition);
                helper->PIFList->Delete(--helper->PIF_POSITION);

                TempVariableLevelManager saved_level;
                TVM->save_level(&saved_level);
                int is_param_list = Optimizer_OptimizeExpression(self, helper, TVM, KEY_P_CLOSE,
                                                       TYPE_OPERATOR,
                                                       ((PREC_TYPE == TYPE_METHOD) || (PREC_TYPE == TYPE_CLASS)) ||
                                                       ((PREC_TYPE == TYPE_VARIABLE) && (PREC_PREC_ID == KEY_DLL_CALL)),
                                                       0,
                                                       //===========//
                                                       0, PREC_AE
                                                       //===========//
                                                       );
                TVM->restore_level(&saved_level);

                LAST_OP = NULL;
                LAST_OP_2 = NULL;
                POP_CHAR(helper->_clean_condition);
                continue;
            } else
            if ((AE->ID == KEY_P_CLOSE) && (is_for_exp)) {
                helper->_clean_condition = 1;
                helper->PIFList->Delete(--helper->PIF_POSITION);
                AE     = 0;
                VALID  = 1;
                result = -KEY_COMMA;
                break;
            } else
            if (AE->ID == KEY_INDEX_OPEN) {
                TempVariableLevelManager saved_level;
                TVM->save_level(&saved_level);
                if ((PREC_TYPE == TYPE_KEYWORD) ||
                    (PREC_TYPE == TYPE_OPERATOR) ||
                    (PREC_TYPE == TYPE_SEPARATOR) ||
                    (PREC_TYPE == -1)) {
                    Optimizer_OptimizeArray(self, helper, TVM);
                    if (is_array) {
                        helper->_clean_condition = 0;
                    }
                } else {
                    Optimizer_OptimizeExpression(self, helper, TVM, KEY_INDEX_CLOSE, TYPE_OPERATOR, 0, 0);
                    if (is_array) {
                        helper->_clean_condition = 0;
                    }
                }
                TVM->restore_level(&saved_level);

                LAST_OP = NULL;
                LAST_OP_2 = NULL;
                continue;
            }
        }
        PREC_PREC_TYPE = PREC_TYPE;
        PREC_PREC_ID   = PREC_ID;
        PREC_TYPE      = AE->TYPE;
        PREC_ID        = AE->ID;

        PREC_AE = AE;
    }

#ifdef OPTIONAL_SEPARATOR
    if ((!helper->PIFOwner->STRICT_MODE) && (!VALID) && (VALID_EXPR)) {
        if ((AE) && (TYPE == TYPE_SEPARATOR) && (ID == KEY_SEP) && (!MARKER)) {
            helper->_clean_condition = 1;
            helper->PIF_POSITION--;
            MARKER = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
            AE     = 0;
            VALID  = 1;
        }
    }
#endif
    if (OPEN_END)
        VALID = 1;
    if (!VALID) {
        AE = 0;
        if ((TYPE == TYPE_OPERATOR) && (ID == KEY_P_CLOSE)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR500, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 500, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        } else
        if ((TYPE == TYPE_OPERATOR) && (ID == KEY_INDEX_CLOSE)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR510, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 510, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        } else
        if ((TYPE == TYPE_SEPARATOR) && (ID == KEY_SEP)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR520, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 520, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        } else {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR490, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 490, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        }
        return -1;
    } else {
        AE = 0;
        if ((FLAGS == KEY_FOR) && (!ITERATII)) {
            VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
            VD->value  = NULL_STRING;
            VD->USED   = 1;
            VD->nValue = 1;
            VD->TYPE   = VARIABLE_NUMBER;
            VD->BY_REF = 0;
            helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);
            return helper->VDList->Count();
        }

        if ((!ITERATII) && (!IS_PARAM_LIST) && ((TYPE == TYPE_OPERATOR) && (ID == KEY_P_CLOSE))) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR610, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 610, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return -1;
            //}
        }
    }
    FLAGS = 0;

    // Optimizer_Reduce deletes the elements it combines, AE may be one of them
    INTEGER end_line = AE ? AE->_DEBUG_INFO_LINE : LAST_LINE;

    if (Optimizer_Reduce(self, helper, TVM, START_POSITION, IS_PARAM_LIST, MARKER, LAST_LINE, LAST_OP, LAST_OP_2, NO_JUNK))
        return -1;

    if ((helper->PIF_POSITION > START_POSITION + 1) && (!IS_PARAM_LIST) ) {
        helper->PIFOwner->Errors.Add(new AnsiException(ERR490, AE ? AE->_DEBUG_INFO_LINE : LAST_LINE, 490, "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
    }

    if (FIRST_CALL) {
        AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);
        if ((AE) && (AE->_INFO_OPTIMIZED == INFO_TERNARY) && (may_skip_result) && (AE->_HASH_DATA)) {
            // c ? f() : g(); - the value is not used
            Optimizer_EmitTernary(self, helper, AE, NULL, false, false);
            LAST_OP = NULL;
        } else {
            if ((AE) && (AE->_HASH_DATA) && (LAST_OP) && (AE->_HASH_DATA == LAST_OP) && (Optimizer_IsDirectTernary(LAST_OP))) {
                // the assignment will be copied into both branches, so it must not be changed afterwards
                if (may_skip_result)
                    LAST_OP->OperandLeft.TYPE = MAY_IGNORE_RESULT;
                LAST_OP = NULL;
            }
            Optimizer_Require(self, helper, AE);
        }
    }

    if (IS_PARAM_LIST) {
        // on malformed source the method element may have been reduced (and deleted)
        if ((PREC_METHOD) && (helper->PIFOwner->Errors.Count())) {
            bool found = false;
            for (int i = helper->PIFList->Count() - 1; i >= 0; i--)
                if (helper->PIFList->Item(i) == PREC_METHOD) {
                    found = true;
                    break;
                }
            if (!found)
                PREC_METHOD = NULL;
        }
        Optimizer_BuildParameterList(self, helper, START_POSITION, PREC_METHOD, TVM);
        return TYPE_PARAM_LIST;
    }

    if ((LAST_OP) && (may_skip_result)) {
        if ((LAST_OP->Operator.ID == KEY_ASG) && (LAST_OP_2) && (LAST_OP_2->Operator.ID == KEY_NEW) && (LAST_OP_2->Result_ID == LAST_OP->OperandRight.ID)) {
            LAST_OP_2->OperandRight.ID = LAST_OP->OperandLeft.ID;
            NO_JUNK = 1;
        }

        switch (LAST_OP->Operator.ID) {
            case KEY_SUM:
            case KEY_DIF:
            case KEY_LES:
            case KEY_LEQ:
            case KEY_GRE:
            case KEY_GEQ:
            case KEY_EQU:
            case KEY_NEQ:
            case KEY_BAN:
            case KEY_BOR:
            case KEY_CND_NULL:
            case KEY_INDEX_OPEN:
            case KEY_AND:
            case KEY_XOR:
            case KEY_OR:
            case KEY_NOT:
            case KEY_COM:
                helper->PIFOwner->Warning(WRN10008, LAST_OP->Operator._DEBUG_INFO_LINE, 10008, GetKeyWord(LAST_OP->Operator.ID), helper->_DEBUG_INFO_FILENAME);
                break;
            case KEY_ASG:
            case KEY_BY_REF:
            case KEY_ASU:
            case KEY_ADI:
            case KEY_AMU:
            case KEY_INC:
            case KEY_DEC:
            case KEY_SEL:
            default:
                LAST_OP->OperandLeft.TYPE = MAY_IGNORE_RESULT;
                if ((!NO_JUNK) && (LAST_OP->Result_ID == helper->VDList->Count()) && (LAST_OP->Result_ID > helper->LOCAL_VARIABLES) && 
                    (LAST_OP->Operator.ID != KEY_SEL) && (LAST_OP->Operator.ID != KEY_DLL_CALL) && (LAST_OP->Operator.ID != KEY_NEW)) {
                    if (helper->JUNK) {
                        helper->VDList->Delete(LAST_OP->Result_ID - 1);
                        LAST_OP->Result_ID = helper->JUNK;
                    } else
                        helper->JUNK = LAST_OP->Result_ID;
                } else
                if ((!FLAGS) && (TYPE == TYPE_SEPARATOR) && (ID == KEY_SEP)) {
                    // full expression
                    // note that for = operator, this can be executed just for local variables that are not yet assigned a value to
                    // avoid class objects with an overriden = operator
                    if ((((LAST_OP->Operator.ID == KEY_BY_REF) || ((LAST_OP->Operator.ID == KEY_ASG) && ((!helper->PIFOwner->ASG_OVERLOADED) || (TVM->assignments(LAST_OP->OperandLeft.ID) == 1)))) && 
                        (LAST_OP_2) && (LAST_OP_2->Operator.ID == KEY_NEW) && (LAST_OP_2->Result_ID == LAST_OP->OperandRight.ID))) {
                        // NOTE: this will not work for properties
                        // code like this.property =& new A, where property has a setproperty setter
                        // will not work!
                        // the two temporaries can be removed only if they are the last ones: code compiled
                        // later (e.g. a ?: used as a constructor argument) may own higher variables
                        INTEGER high = LAST_OP->Result_ID > LAST_OP_2->Result_ID ? LAST_OP->Result_ID : LAST_OP_2->Result_ID;
                        INTEGER low  = LAST_OP->Result_ID < LAST_OP_2->Result_ID ? LAST_OP->Result_ID : LAST_OP_2->Result_ID;
                        if ((LAST_OP_2->Result_ID != helper->JUNK) && (high == helper->VDList->Count()) && (high - low <= 1)) {
                            if (LAST_OP_2->Result_ID < LAST_OP->Result_ID) {
                                helper->VDList->Delete(LAST_OP_2->Result_ID - 1);
                                helper->VDList->Delete(LAST_OP->Result_ID - 2);
                            } else
                            if (LAST_OP_2->Result_ID > LAST_OP->Result_ID) {
                                helper->VDList->Delete(LAST_OP->Result_ID - 1);
                                helper->VDList->Delete(LAST_OP_2->Result_ID - 2);
                            } else {
                                helper->VDList->Delete(LAST_OP->Result_ID - 1);
                            }
                            // remove variable reference
                            AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);
                            if ((AE) && (AE->TYPE == TYPE_VARIABLE) && (AE->ID == LAST_OP->Result_ID) && (AE->_INFO_OPTIMIZED)) {
                                AE->ID = LAST_OP->OperandLeft.ID;
                                // should never happen
                                if (AE->_HASH_DATA)
                                    AE->_HASH_DATA = NULL;
                            }

                            LAST_OP_2->Result_ID = LAST_OP->OperandLeft.ID;
                            helper->OptimizedPIF->Delete(helper->OptimizedPIF->Count() - 1);

                            // clear next_is_asg flag
                            if (LAST_OP_2->OperandRight.ID) {
                                LAST_OP_2->OperandRight.TYPE = TYPE_CLASS;
                                LAST_OP_2->OperandRight.ID = 0;
                            }

                            // LAST_OP was deleted
                            // set it correctly (not used now) to be used for later optimizations
                            LAST_OP = LAST_OP_2;
                            LAST_OP_2 = NULL;
                        }
                    }
                }
        }
        /* if ((LAST_OP_2) && ((LAST_OP->Operator.ID == KEY_ASG) || (LAST_OP->Operator.ID == KEY_BY_REF)) && (LAST_OP_2->Result_ID == LAST_OP->OperandRight.ID)) {
            if ((LAST_OP_2->Operator.ID != KEY_SEL) && (LAST_OP_2->Operator.ID != KEY_DLL_CALL) && (LAST_OP_2->Operator.ID != KEY_NEW)) {
                if (LAST_OP->Result_ID == VDList->Count())
                    VDList->Delete(LAST_OP->Result_ID - 1);
                if (LAST_OP_2->Result_ID == VDList->Count())
                    VDList->Delete(LAST_OP_2->Result_ID - 1);
                LAST_OP_2->Result_ID = LAST_OP->OperandLeft.ID;
                helper->OptimizedPIF->Delete(helper->OptimizedPIF->Count() - 1);
            }
        } */
    }
    return result;
}

INTEGER Optimizer_OptimizeKeyWord(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM, INTEGER ID, INTEGER TYPE) {
    INTEGER            STATAMENT_POS;
    INTEGER            ITER_POS;
    AnalizerElement    *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION++);
    AnalizerElement    *tempAE;
    INTEGER            Line               = AE->_DEBUG_INFO_LINE;
    INTEGER            result             = 0;
    OptimizedElement   *OE                = 0;
    OptimizedElement   *OEgoto            = 0;
    INTEGER            NOT_TRUE_POSITION  = 0;
    INTEGER            TEMP_STATAMENT_POS = 0;
    INTEGER            temp_result;
    AnsiList           *PUSHED_BREAK_Elements    = helper->BREAK_Elements;
    AnsiList           *PUSHED_CONTINUE_Elements = helper->CONTINUE_Elements;
    AnsiList           *PUSHED_OptimizedPIF      = 0;
    AnsiList           *TEMP_OptimizedPIF        = 0;
    VariableDESCRIPTOR *VDTemp;

    switch (AE->ID) {
        case KEY_CONTINUE:
            if (! helper->CONTINUE_Elements) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR600, AE->_DEBUG_INFO_LINE, 600, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                return 0;
            }
            OEgoto = new OptimizedElement;
            OEgoto->Operator._DEBUG_INFO_LINE = Line;
            OEgoto->Operator.TYPE        = TYPE_OPTIMIZED_KEYWORD;
            OEgoto->Operator.ID          = KEY_OPTIMIZED_GOTO;
            OEgoto->Result_ID            = 0;
            MAKE_NULL(OEgoto->OperandLeft);
            MAKE_NULL(OEgoto->OperandRight);
            OEgoto->OperandReserved.ID   = helper->OptimizedPIF->Count() + 1;
            OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
            helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);
            helper->CONTINUE_Elements->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);

#ifdef OPTIONAL_SEPARATOR
            if (helper->PIFOwner->STRICT_MODE) {
                if ((((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->TYPE != TYPE_SEPARATOR) ||
                    (((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->ID != KEY_SEP)) {
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR580, AE->_DEBUG_INFO_LINE, 580, ((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                    return 0;
                }
                helper->PIF_POSITION++;
            } else
            if ((((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->TYPE == TYPE_SEPARATOR) && (((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->ID == KEY_SEP))
                helper->PIF_POSITION++;
#else
            if ((((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->TYPE != TYPE_SEPARATOR) ||
                (((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->ID != KEY_SEP)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR580, AE->_DEBUG_INFO_LINE, 580, ((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION))->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                return 0;
            }
            helper->PIF_POSITION++;
#endif
            break;

        case KEY_BREAK:
            if (!helper->BREAK_Elements) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR590, AE->_DEBUG_INFO_LINE, 590, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                return 0;
            }
            OEgoto = new OptimizedElement;
            OEgoto->Operator._DEBUG_INFO_LINE = Line;
            OEgoto->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OEgoto->Operator.ID   = KEY_OPTIMIZED_GOTO;
            OEgoto->Result_ID     = 0;
            MAKE_NULL(OEgoto->OperandLeft);
            MAKE_NULL(OEgoto->OperandRight);
            OEgoto->OperandReserved.ID   = helper->OptimizedPIF->Count() + 1;
            OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
            helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);
            helper->BREAK_Elements->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);

            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
#ifdef OPTIONAL_SEPARATOR
            if (helper->PIFOwner->STRICT_MODE) {
                if ((!tempAE) || (tempAE->TYPE != TYPE_SEPARATOR) || (tempAE->ID != KEY_SEP)) {
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR580, AE->_DEBUG_INFO_LINE, 580, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                    return 0;
                }
                helper->PIF_POSITION++;
            } else
            if ((tempAE) && (tempAE->TYPE == TYPE_SEPARATOR) && (tempAE->ID == KEY_SEP))
                helper->PIF_POSITION++;
#else
            if ((!tempAE) || (tempAE->TYPE != TYPE_SEPARATOR) || (tempAE->ID != KEY_SEP)) {
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR580, AE->_DEBUG_INFO_LINE, 580, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                return 0;
            }
            helper->PIF_POSITION++;
#endif
            break;

        case KEY_END:
            return KEY_END;

        case KEY_BEGIN:
            while ((result != -1) && (result != KEY_END)) {
                result = Optimizer_OptimizeAny(self, helper, TVM);
            }
            break;

        case KEY_IF:
            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

            if ((!tempAE) || (tempAE->TYPE != TYPE_OPERATOR) || (tempAE->ID != KEY_P_OPEN)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR1201, AE->_DEBUG_INFO_LINE, 1201, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }

            helper->PIFList->Delete(helper->PIF_POSITION);

            STATAMENT_POS = helper->OptimizedPIF->Count();

            Optimizer_OptimizeExpression(self, helper, TVM, KEY_P_CLOSE, TYPE_OPERATOR);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_IF;
            MAKE_NULL(OE->OperandLeft);
            Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1), &OE->OperandRight);
            OE->Result_ID = 0;
            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

            {
                TempVariableLevelManager level;
                TVM->push_level(&level);
                Optimizer_OptimizeAny(self, helper, TVM);
                TVM->pop_level();
            }

            OE->OperandReserved.ID   = helper->OptimizedPIF->Count();
            OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

            AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
            if ((AE) && (AE->TYPE == TYPE_KEYWORD) && (AE->ID == KEY_ELSE)) {
                helper->PIF_POSITION++;
                OE->OperandReserved.ID++;

                OEgoto = new OptimizedElement;
                OEgoto->Operator._DEBUG_INFO_LINE = Line;
                OEgoto->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
                OEgoto->Operator.ID   = KEY_OPTIMIZED_GOTO;
                OEgoto->Result_ID     = 0;
                MAKE_NULL(OEgoto->OperandLeft);
                MAKE_NULL(OEgoto->OperandRight);

                OEgoto->OperandReserved.ID   = 0;
                OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
                helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);
                
                AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
                if ((!AE) || ((AE->TYPE == TYPE_KEYWORD) && (AE->ID == KEY_END)))
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR531, AE ? AE->_DEBUG_INFO_LINE : Line, 531, AE ? AE->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);

                TempVariableLevelManager level;
                TVM->push_level(&level);
                Optimizer_OptimizeAny(self, helper, TVM);
                TVM->pop_level();
                OEgoto->OperandReserved.ID = helper->OptimizedPIF->Count();
            }
            break;

        case KEY_ELSE:
            helper->PIFOwner->Errors.Add(new AnsiException(ERR530, AE->_DEBUG_INFO_LINE, 530, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 0;

        case KEY_CATCH:
            helper->PIFOwner->Errors.Add(new AnsiException(ERR560, AE->_DEBUG_INFO_LINE, 560, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 0;

        case KEY_ECHO:
            STATAMENT_POS = helper->OptimizedPIF->Count();
            tempAE        = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
#ifdef OPTIONAL_SEPARATOR
            if ((!tempAE) || ((((tempAE->TYPE == TYPE) && (tempAE->ID == ID)) || ((!helper->PIFOwner->STRICT_MODE) && (tempAE->_DEBUG_INFO_LINE != AE->_DEBUG_INFO_LINE))))) {
#else
            if ((!tempAE) || ((tempAE->TYPE == TYPE) && (tempAE->ID == ID))) {
#endif
                helper->PIFOwner->Errors.Add(new AnsiException(ERR495, AE->_DEBUG_INFO_LINE, 495, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                break;
            }
            Optimizer_OptimizeExpression(self, helper, TVM, ID, TYPE);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_ECHO;

            //--------------------------------//
            Optimizer_CopyElementAA(0, &OE->OperandLeft);
            //--------------------------------//
            Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1), &OE->OperandRight);
            OE->Result_ID = 0;
            MAKE_NULL(OE->OperandReserved);
            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
            break;

        case KEY_RETURN:
            if (helper->PIFOwner->PROFILE_DRIVEN)
                Optimizer_AddProfilerCode(helper, 1);

            STATAMENT_POS = helper->OptimizedPIF->Count();
            tempAE        = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_RETURN;
            //--------------------------------//
            Optimizer_CopyElementAA(0, &OE->OperandLeft);
            //--------------------------------//

#ifdef OPTIONAL_SEPARATOR
            if ((tempAE) && (((tempAE->TYPE == TYPE) && (tempAE->ID == ID)) || ((!helper->PIFOwner->STRICT_MODE) && (tempAE->_DEBUG_INFO_LINE != AE->_DEBUG_INFO_LINE)))) {
#else
            if ((tempAE) && (tempAE->TYPE == TYPE) && (tempAE->ID == ID)) {
#endif
                Optimizer_CopyElementAA((AnalizerElement *)NULL, &OE->OperandRight);
                helper->NO_WARNING_EMPTY = 1;
            } else {
                Optimizer_OptimizeExpression(self, helper, TVM, ID, TYPE, 0, 0);
                tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);
                if ((tempAE) && (tempAE->_INFO_OPTIMIZED == INFO_TERNARY) && (tempAE->_HASH_DATA)) {
                    // return c ? a : b - a return in each branch
                    OE->Result_ID = 0;
                    MAKE_NULL(OE->OperandRight);
                    MAKE_NULL(OE->OperandReserved);
                    Optimizer_EmitTernary(self, helper, tempAE, OE, true, true);
                    break;
                }
                Optimizer_Require(self, helper, tempAE);
                Optimizer_CopyElementAA(tempAE, &OE->OperandRight);
            }

            OE->Result_ID = 0;
            MAKE_NULL(OE->OperandReserved);
            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
            break;

        case KEY_TRY:
            TEMP_STATAMENT_POS = helper->CATCH_ELEMENT;

            STATAMENT_POS = helper->OptimizedPIF->Count();

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_TRY_CATCH;
            OE->Result_ID     = 0;

            //----------------------------------------------

            //----------------------------------------------
            Optimizer_CopyElementAA(0, &OE->OperandRight);
            //----------------------------------------------

            Optimizer_CopyElementAA(0, &OE->OperandLeft);
            OE->OperandLeft.ID = helper->CATCH_ELEMENT;
            //----------------------------------------------
            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

            helper->CATCH_ELEMENT = helper->OptimizedPIF->Count();

            // the try body may be left at any point by an exception: use its own level
            {
                TempVariableLevelManager level;
                TVM->push_level(&level);
                Optimizer_OptimizeAny(self, helper, TVM);
                TVM->pop_level();
            }

            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
            if ((!tempAE) || (tempAE->TYPE != TYPE_KEYWORD) || (tempAE->ID != KEY_CATCH)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR540, AE->_DEBUG_INFO_LINE, 540, tempAE ? tempAE->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                return 0;
            }
            helper->PIF_POSITION++;
            helper->PIFList->Delete(helper->PIF_POSITION);
            Optimizer_OptimizeExpression(self, helper, TVM, KEY_P_CLOSE, TYPE_OPERATOR);

            tempAE        = ((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1));
            OE->Result_ID = ((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1))->ID;
            VDTemp        = (VariableDESCRIPTOR *)helper->VDList->Item(OE->Result_ID - 1);
            if ((VDTemp) && (VDTemp->BY_REF == 2))
                helper->PIFOwner->Errors.Add(new AnsiException(ERR541, AE->_DEBUG_INFO_LINE, 541, tempAE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);

            STATAMENT_POS = helper->OptimizedPIF->Count() + 1;

            // setez GO-TO-ul
            OEgoto = new OptimizedElement;
            OEgoto->Operator._DEBUG_INFO_LINE = Line;
            OEgoto->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OEgoto->Operator.ID   = KEY_OPTIMIZED_GOTO;
            OEgoto->Result_ID     = 0;
            MAKE_NULL(OEgoto->OperandLeft);
            MAKE_NULL(OEgoto->OperandRight);

            OEgoto->OperandReserved.ID   = 0;
            OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

            helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);

            OE->OperandReserved.ID   = STATAMENT_POS;
            OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

            {
                TempVariableLevelManager level;
                TVM->push_level(&level);
                Optimizer_OptimizeAny(self, helper, TVM);
                TVM->pop_level();
            }
            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_END_CATCH;

            helper->CATCH_ELEMENT = TEMP_STATAMENT_POS;

            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

            OEgoto->OperandReserved.ID = helper->OptimizedPIF->Count() - 1;
            break;

        case KEY_THROW:
            if (helper->PIFOwner->PROFILE_DRIVEN)
                Optimizer_AddProfilerCode(helper, 2);
            STATAMENT_POS = helper->OptimizedPIF->Count();
            Optimizer_OptimizeExpression(self, helper, TVM, ID, TYPE);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_THROW;
            MAKE_NULL(OE->OperandLeft);
            //--------------------------------//
            //--------------------------------//

            Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1), &OE->OperandRight);
            OE->Result_ID = 0;
            MAKE_NULL(OE->OperandReserved);
            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
            break;

        case KEY_DO:
            STATAMENT_POS     = helper->OptimizedPIF->Count();
            helper->has_loops = 1;
            TVM->reset_all_levels();
            helper->CONTINUE_Elements = new AnsiList(0);
            helper->BREAK_Elements    = new AnsiList(0);
            // no need to push/pop level, do statements are executed at least once
            Optimizer_OptimizeAny(self, helper, TVM);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_IF;
            MAKE_NULL(OE->OperandLeft);
            //--------------------------------//
            //--------------------------------//

            OE->Result_ID = 0;

            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
            if ((!tempAE) || (tempAE->TYPE != TYPE_KEYWORD) ||
                (tempAE->ID != KEY_WHILE)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR550, AE->_DEBUG_INFO_LINE, 550, tempAE ? tempAE->_PARSE_DATA : AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME), DATA_EXCEPTION);
                delete OE;
                delete helper->CONTINUE_Elements;
                helper->CONTINUE_Elements = PUSHED_CONTINUE_Elements;
                delete helper->BREAK_Elements;
                helper->BREAK_Elements = PUSHED_BREAK_Elements;
                return 0;
            }
            helper->PIF_POSITION++;

            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

            if ((!tempAE) || (tempAE->TYPE != TYPE_OPERATOR) || (tempAE->ID != KEY_P_OPEN)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR1201, AE->_DEBUG_INFO_LINE, 1201, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }

            helper->PIFList->Delete(helper->PIF_POSITION);
            TEMP_STATAMENT_POS = helper->OptimizedPIF->Count();
            Optimizer_OptimizeExpression(self, helper, TVM, KEY_P_CLOSE, TYPE_OPERATOR);

            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

            Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1), &OE->OperandRight);

            NOT_TRUE_POSITION        = helper->OptimizedPIF->Count() + 1;
            OE->OperandReserved.ID   = NOT_TRUE_POSITION;
            OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

            // setez GO-TO-ul
            OEgoto = new OptimizedElement;
            OEgoto->Operator._DEBUG_INFO_LINE = Line;
            OEgoto->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OEgoto->Operator.ID   = KEY_OPTIMIZED_GOTO;
            OEgoto->Result_ID     = 0;
            MAKE_NULL(OEgoto->OperandLeft);
            MAKE_NULL(OEgoto->OperandRight);

            OEgoto->OperandReserved.ID   = STATAMENT_POS;
            OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
            helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);

            END_WHILE_CYCLE(TEMP_STATAMENT_POS, NOT_TRUE_POSITION);
            helper->NO_WARNING_EMPTY = 1;
            tempAE           = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
#ifdef OPTIONAL_SEPARATOR
            if (helper->PIFOwner->STRICT_MODE) {
                if ((!tempAE) || (tempAE->TYPE != TYPE_SEPARATOR) || (tempAE->ID != KEY_SEP))
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR340, tempAE ? tempAE->_DEBUG_INFO_LINE : Line, 340, tempAE ? tempAE->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            } else
            if ((tempAE) && ((tempAE->TYPE != TYPE_SEPARATOR) || (tempAE->ID != KEY_SEP)))
                helper->PIF_POSITION--;
#else
            if ((!tempAE) || (tempAE->TYPE != TYPE_SEPARATOR) || (tempAE->ID != KEY_SEP)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR340, tempAE ? tempAE->_DEBUG_INFO_LINE : Line, 340, tempAE ? tempAE->_PARSE_DATA.c_str() : "", helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }
#endif
            break;

        case KEY_WHILE:
            helper->has_loops = 1;
            TVM->reset_all_levels();
            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

            if ((!tempAE) || (tempAE->TYPE != TYPE_OPERATOR) || (tempAE->ID != KEY_P_OPEN)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR1201, AE->_DEBUG_INFO_LINE, 1201, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }

            helper->PIFList->Delete(helper->PIF_POSITION);

            STATAMENT_POS = helper->OptimizedPIF->Count();
            Optimizer_OptimizeExpression(self, helper, TVM, KEY_P_CLOSE, TYPE_OPERATOR);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_IF;
            MAKE_NULL(OE->OperandLeft);
            //--------------------------------//
            //--------------------------------//
            Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1), &OE->OperandRight);
            OE->Result_ID = 0;

            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

            helper->CONTINUE_Elements = new AnsiList(0);
            helper->BREAK_Elements    = new AnsiList(0);

            {
                TempVariableLevelManager level;
                TVM->push_level(&level);
                Optimizer_OptimizeAny(self, helper, TVM);
                TVM->pop_level();
            }

            NOT_TRUE_POSITION        = helper->OptimizedPIF->Count() + 1;
            OE->OperandReserved.ID   = NOT_TRUE_POSITION;
            OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

            // setez GO-TO-ul
            OEgoto = new OptimizedElement;
            OEgoto->Operator._DEBUG_INFO_LINE = Line;
            OEgoto->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OEgoto->Operator.ID   = KEY_OPTIMIZED_GOTO;
            OEgoto->Result_ID     = 0;
            MAKE_NULL(OEgoto->OperandLeft);
            MAKE_NULL(OEgoto->OperandRight);

            OEgoto->OperandReserved.ID   = STATAMENT_POS;
            OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
            helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);

            END_WHILE_CYCLE(STATAMENT_POS, NOT_TRUE_POSITION);
            break;

        case KEY_FOR:
            helper->has_loops = 1;
            TVM->reset_all_levels();
            tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

            if ((!tempAE) || (tempAE->TYPE != TYPE_OPERATOR) || (tempAE->ID != KEY_P_OPEN)) {
                helper->PIFOwner->Errors.Add(new AnsiException(ERR1201, AE->_DEBUG_INFO_LINE, 1201, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            }

            helper->PIFList->Delete(helper->PIF_POSITION);
            Optimizer_OptimizeForExpression(self, helper, TVM);

            STATAMENT_POS = helper->OptimizedPIF->Count();
            temp_result   = Optimizer_OptimizeExpression(self, helper, TVM, KEY_SEP, TYPE_SEPARATOR, 0, 1, KEY_FOR);

            OE = new OptimizedElement;
            OE->Operator._DEBUG_INFO_LINE = Line;
            OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OE->Operator.ID   = KEY_OPTIMIZED_IF;
            MAKE_NULL(OE->OperandLeft);
            //--------------------------------//
            //--------------------------------//

            if (temp_result <= 0) {
                Optimizer_CopyElementAA((AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1), &OE->OperandRight);
            } else {
                OE->OperandRight._DEBUG_INFO_LINE = 0;
                OE->OperandRight._HASH_DATA       = 0;
                OE->OperandRight._INFO_OPTIMIZED  = 0;
                OE->OperandRight.ID   = helper->VDList->Count();
                OE->OperandRight.TYPE = TYPE_VARIABLE;
            }
            OE->Result_ID = 0;

            helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

            TEMP_STATAMENT_POS = helper->OptimizedPIF->Count() + 1;
            // ============ v2 ================== //
            PUSHED_OptimizedPIF = helper->OptimizedPIF;
            {
                TempVariableLevelManager inc_level;
                TVM->push_level(&inc_level);
                helper->OptimizedPIF = new AnsiList(0);
                Optimizer_OptimizeForExpression(self, helper, TVM, true);
                TVM->pop_level();
            }
            TEMP_OptimizedPIF   = helper->OptimizedPIF;
            helper->OptimizedPIF        = PUSHED_OptimizedPIF;
            PUSHED_OptimizedPIF = 0;
            // ========== end v2 ================ //

            helper->CONTINUE_Elements = new AnsiList(0);
            helper->BREAK_Elements    = new AnsiList(0);

            {
                TempVariableLevelManager level;
                TVM->push_level(&level);
                Optimizer_OptimizeAny(self, helper, TVM);
                TVM->pop_level();
            }
            // =================== v2 ====================//
            ITER_POS = helper->OptimizedPIF->Count();
            if (TEMP_OptimizedPIF) {
                int count       = TEMP_OptimizedPIF->Count();
                int delta_count = helper->OptimizedPIF->Count();
                for (int i2 = 0; i2 < count; i2++) {
                    OptimizedElement *OE_P = (OptimizedElement *)TEMP_OptimizedPIF->Item(i2);
                    if ((OE_P) && (OE_P->Operator.TYPE == TYPE_OPTIMIZED_KEYWORD)) {
                        if ((OE_P->Operator.ID == KEY_OPTIMIZED_GOTO) || (OE_P->Operator.ID == KEY_OPTIMIZED_IF))
                            OE_P->OperandReserved.ID += delta_count;
                    }
                }
                helper->OptimizedPIF->GetFromList(TEMP_OptimizedPIF);
                delete TEMP_OptimizedPIF;
            }
            // ================= end v2 ==================//
            NOT_TRUE_POSITION        = helper->OptimizedPIF->Count() + 1;
            OE->OperandReserved.ID   = NOT_TRUE_POSITION;
            OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;

            // setez GO-TO-ul
            OEgoto = new OptimizedElement;
            OEgoto->Operator._DEBUG_INFO_LINE = Line;
            OEgoto->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
            OEgoto->Operator.ID   = KEY_OPTIMIZED_GOTO;
            OEgoto->Result_ID     = 0;
            MAKE_NULL(OEgoto->OperandLeft);
            MAKE_NULL(OEgoto->OperandRight);

            OEgoto->OperandReserved.ID   = STATAMENT_POS;
            OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
            helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);

            END_WHILE_CYCLE(ITER_POS, NOT_TRUE_POSITION);
            break;

        case KEY_SWITCH:
            helper->PIF_POSITION--;
            helper->PIFList->Delete(helper->PIF_POSITION);
            Optimizer_OptimizeSwitch(self, helper, TVM);
            break;

        default:
            helper->PIFOwner->Errors.Add(new AnsiException(ERR570, AE->_DEBUG_INFO_LINE, 570, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            return 0;
    }
    return 0;
}

INTEGER Optimizer_OptimizeSwitch(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM) {
    AnalizerElement *tempAE    = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
    AnalizerElement *newAE     = 0;
    AnalizerElement *EXPR_ELEM = 0;
    unsigned short _DEBUG_INFO_LINE = 0;
    if ((!tempAE) || (tempAE->TYPE != TYPE_OPERATOR) || (tempAE->ID != KEY_P_OPEN)) {
        helper->PIFOwner->Errors.Add(new AnsiException(ERR1201, tempAE ? tempAE->_DEBUG_INFO_LINE : 0, 1201, (tempAE ? tempAE->_PARSE_DATA.c_str(): ""), helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        if (!tempAE) {
            return -1;
        }
    }

    helper->PIFList->Delete(helper->PIF_POSITION);
    Optimizer_OptimizeExpression(self, helper, TVM, KEY_P_CLOSE, TYPE_OPERATOR);

    AnalizerElement *AE_SWITCH_EXPR = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);

    tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

    if ((!tempAE) || (tempAE->TYPE != TYPE_KEYWORD) || (tempAE->ID != KEY_BEGIN)) {
        helper->PIFOwner->Errors.Add(new AnsiException(ERR1200, tempAE ? tempAE->_DEBUG_INFO_LINE : 0, 1200, (tempAE ? tempAE->_PARSE_DATA.c_str() : ""), helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
        if (!tempAE) {
            return -1;
        }
    }
    helper->PIFList->Delete(helper->PIF_POSITION);

    bool have_cases = true;

    AnsiList *PUSHED_BREAK_Elements = helper->BREAK_Elements;
    helper->BREAK_Elements = new AnsiList(0);
    OptimizedElement *OE;
    OptimizedElement *OEgoto;

    bool prec_is_case = false;
    while (have_cases) {
        AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
        if ((!AE) || (AE->TYPE != TYPE_KEYWORD)) {
            helper->PIFOwner->Errors.Add(new AnsiException(ERR1202, AE ? AE->_DEBUG_INFO_LINE : 0, 1202, (AE ? AE->_PARSE_DATA.c_str() : ""), helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
            break;
        }
        _DEBUG_INFO_LINE = AE->_DEBUG_INFO_LINE;
        switch (AE->ID) {
            case KEY_CASE:
                if (prec_is_case) {
                    OEgoto = new OptimizedElement;
                    OEgoto->Operator._DEBUG_INFO_LINE = _DEBUG_INFO_LINE;
                    OEgoto->Operator.TYPE        = TYPE_OPTIMIZED_KEYWORD;
                    OEgoto->Operator.ID          = KEY_OPTIMIZED_GOTO;
                    OEgoto->Result_ID            = 0;
                    MAKE_NULL(OEgoto->OperandLeft);
                    MAKE_NULL(OEgoto->OperandRight);
                    OEgoto->OperandReserved.ID   = 0;
                    OEgoto->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
                    helper->OptimizedPIF->Add(OEgoto, DATA_OPTIMIZED_ELEMENT);
                    OE->OperandReserved.ID++;
                }

                helper->PIFList->Delete(helper->PIF_POSITION);
                newAE = new AnalizerElement;

                Optimizer_CopyElementAA(AE_SWITCH_EXPR, newAE);
                helper->PIFList->Insert(newAE, helper->PIF_POSITION, DATA_ANALIZER_ELEMENT);

                newAE                   = new AnalizerElement;
                newAE->ID               = KEY_EQU;
                newAE->TYPE             = TYPE_OPERATOR;
                newAE->_PARSE_DATA      = (char *)EQU;
                newAE->_HASH_DATA       = 0;
                newAE->_DEBUG_INFO_LINE = _DEBUG_INFO_LINE;
                newAE->_INFO_OPTIMIZED  = 0;

                helper->PIFList->Insert(newAE, helper->PIF_POSITION + 1, DATA_ANALIZER_ELEMENT);

                Optimizer_OptimizeExpression(self, helper, TVM, KEY_CND_2, TYPE_OPERATOR);

                EXPR_ELEM = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION - 1);

                OE = new OptimizedElement;
                OE->Operator._DEBUG_INFO_LINE = _DEBUG_INFO_LINE;
                OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
                OE->Operator.ID   = KEY_OPTIMIZED_IF;
                MAKE_NULL(OE->OperandLeft);
                Optimizer_CopyElementAA(EXPR_ELEM, &OE->OperandRight);
                OE->Result_ID = 0;
                helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);

                if (prec_is_case) {
                    OEgoto->OperandReserved.ID = helper->OptimizedPIF->Count();
                }

                {
                    TempVariableLevelManager level;
                    TVM->push_level(&level);
                    while (true) {
                        tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
                        if (!tempAE) {
                            break;
                        }

                        if ((tempAE->TYPE == TYPE_KEYWORD) &&
                            ((tempAE->ID == KEY_CASE) ||
                             (tempAE->ID == KEY_DEFAULT) ||
                             (tempAE->ID == KEY_END))) {
                            break;
                        }
                        Optimizer_OptimizeAny(self, helper, TVM);
                    }
                    TVM->pop_level();
                }
                OE->OperandReserved.ID   = helper->OptimizedPIF->Count();
                OE->OperandReserved.TYPE = TYPE_OPTIMIZED_JUMP_ADR;
                prec_is_case             = true;
                break;

            case KEY_DEFAULT:
                helper->PIFList->Delete(helper->PIF_POSITION);
                tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
                if ((!tempAE) || (tempAE->TYPE != TYPE_OPERATOR) || (tempAE->ID != KEY_CND_2)) {
                    helper->PIFOwner->Errors.Add(new AnsiException(ERR1203, tempAE ? tempAE->_DEBUG_INFO_LINE : 0, 1203, (tempAE ? tempAE->_PARSE_DATA.c_str() : ""), helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                    END_SWITCH(0);
                    return -1;
                }
                helper->PIFList->Delete(helper->PIF_POSITION);

                {
                    TempVariableLevelManager level;
                    TVM->push_level(&level);
                    while (true) {
                        tempAE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
                        if (!tempAE) {
                            break;
                        }

                        if ((tempAE->TYPE == TYPE_KEYWORD) &&
                            ((tempAE->ID == KEY_CASE) ||
                             (tempAE->ID == KEY_DEFAULT) ||
                             (tempAE->ID == KEY_END))) {
                            break;
                        }
                        Optimizer_OptimizeAny(self, helper, TVM);
                    }
                    TVM->pop_level();
                }
                prec_is_case = false;
                break;

            case KEY_END:
                // end of cases ...
                helper->PIFList->Delete(helper->PIF_POSITION);
                have_cases = false;
                break;

            default:
                helper->PIFOwner->Errors.Add(new AnsiException(ERR1202, AE->_DEBUG_INFO_LINE, 1202, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                END_SWITCH(0);
                return -1;
        }
    }
    END_SWITCH(helper->OptimizedPIF->Count());
    return 0;
}

INTEGER Optimizer_OptimizeForExpression(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM, bool is_increment) {
    while (1) {
        AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);
        if (!AE) {
            return -1;
        }

        if (AE->TYPE == TYPE_SEPARATOR) {
            return 0;
        }

        helper->NO_WARNING_EMPTY = 1;
        helper->NO_WARNING_ATTR  = 1;
        int result = Optimizer_OptimizeExpression(self, helper, TVM, KEY_COMMA, TYPE_OPERATOR, 0, 1, KEY_COMMA, 0, 1);
        helper->NO_WARNING_EMPTY = 0;
        helper->NO_WARNING_ATTR  = 0;
        if (result == -KEY_COMMA) {
            return 0;
        }
    }
    return 0;
}

INTEGER Optimizer_OptimizeAny(struct Optimizer *self, struct OptimizerHelper *helper, TempVariableManager *TVM, INTEGER ID, INTEGER TYPE, char FLAGS) {
    AnalizerElement *AE = (AnalizerElement *)helper->PIFList->Item(helper->PIF_POSITION);

    TVM->Reset();
    if (!AE) {
        return -1;
    }
    if (AE->TYPE == TYPE_SEPARATOR) {
        if (helper->NO_WARNING_EMPTY) {
            helper->NO_WARNING_EMPTY = 0;
        } else {
            helper->PIFOwner->Warning(WRN10002, AE->_DEBUG_INFO_LINE, 10002, AE->_PARSE_DATA, helper->_DEBUG_INFO_FILENAME);
        }
    } else
    if ((helper->PIFOwner->DebugOn) && (AE->_DEBUG_INFO_LINE != helper->LAST_DEBUG_TRAP)) {
        helper->LAST_DEBUG_TRAP = AE->_DEBUG_INFO_LINE;
        OptimizedElement *OE = new OptimizedElement;
        OE->Operator._DEBUG_INFO_LINE = AE->_DEBUG_INFO_LINE;
        OE->Operator.TYPE = TYPE_OPTIMIZED_KEYWORD;
        OE->Operator.ID   = KEY_OPTIMIZED_DEBUG_TRAP;
        helper->OptimizedPIF->Add(OE, DATA_OPTIMIZED_ELEMENT);
    }
    if (AE->TYPE != TYPE_KEYWORD) {
        return Optimizer_OptimizeExpression(self, helper, TVM, ID, TYPE, 0, 1, FLAGS, NULL, 1);
    } else {
        return Optimizer_OptimizeKeyWord(self, helper, TVM, ID, TYPE);
    }
    return 0;
}

int Optimizer_CanInline(struct Optimizer *self, ClassMember *owner, const char **remotename) {
    RuntimeOptimizedElement *OE, *OE2;
    if (owner->PARAMETERS_COUNT != owner->MUST_PARAMETERS_COUNT)
        return 0;
    if (self->codeCount == 2) {
        OE = &self->CODE[0];
        if ((OE) && (OE->Operator_ID == KEY_DLL_CALL) && 
            (OE->OperandLeft_ID == STATIC_CLASS_DLL) && 
            (OE->OperandReserved_TYPE == TYPE_PARAM_LIST) && (OE->OperandReserved_ID <= self->paramCount)) {
            // check parameters

            ParamList *pl = NULL;
            int parameters = 0;
            if (OE->OperandReserved_ID > 0) {
                pl = &self->PARAMS[OE->OperandReserved_ID - 1];
                parameters = pl->COUNT;
            }

            if (owner->PARAMETERS_COUNT != parameters)
                return 0;

            OE2 = &self->CODE[1];
            if ((!OE2) || (OE2->Operator_ID != KEY_OPTIMIZED_RETURN) || 
                (OE2->OperandRight_ID != OE->Result_ID))
                return 0;

            // parameters order different ?
            for (int i = 0; i < owner->PARAMETERS_COUNT; i++) {
                INTEGER index = DELTA_UNREF(pl, pl->PARAM_INDEX) [i];
                if (index != i + 2)
                    return 0;
            }
            if (remotename)
                *remotename = OE->OperandRight_PARSE_DATA.c_str();

            return OE->OperandRight_ID;
        }
    }
    return 0;
}

int Optimizer_Optimize(struct Optimizer *self, PIFAlizator *P) {
    OptimizerHelper *helper = Optimizer_GetHelper(P);
    TempVariableManager TVM(helper->VDList);

    TempVariableLevelManager level;
    TVM.push_level(&level);

    if (helper->PIFList->Count() == 1) {
        helper->NO_WARNING_EMPTY = 1;
    }
    int start_ref = -1;
    if (helper->PIFOwner->PROFILE_DRIVEN)
        Optimizer_AddProfilerCode(helper, 0);
    helper->JUNK = 0;
    while (helper->PIF_POSITION < helper->PIFList->Count())
        Optimizer_OptimizeAny(self, helper, &TVM);

    if (helper->PIFOwner->PROFILE_DRIVEN)
        Optimizer_AddProfilerCode(helper, 1);

    TVM.pop_level();

    Optimizer_GenerateIntermediateCode(self, P, &TVM);
    // broken by latest optimizations !!!
    // moved optimization into OptimizeExpression
    // Optimizer_OptimizePass2(helper);
    return 0;
}

void Optimizer_RemoveCode(struct OptimizerHelper *helper, INTEGER index) {
    delete (OptimizedElement *)helper->OptimizedPIF->Remove(index);
    int count = helper->OptimizedPIF->Count();
    for (INTEGER i = 0; i < count; i++) {
        OptimizedElement *CUR = (OptimizedElement *)helper->OptimizedPIF->Item(i);
        switch (CUR->Operator.ID) {
            case KEY_OPTIMIZED_GOTO:
            case KEY_OPTIMIZED_IF:
            case KEY_OPTIMIZED_TRY_CATCH:
                if (CUR->OperandReserved.ID >= index)
                    CUR->OperandReserved.ID--;
                break;
        }
    }
}

void Optimizer_OptimizePass2(OptimizerHelper *helper) {
    int count = helper->OptimizedPIF->Count() - 1;
    OptimizedElement *CUR = 0;
    OptimizedElement *NEXT = 0;
    OptimizedElement *PREV = 0;
    OptimizedElement *JUMP = 0;
    for (INTEGER i = 0; i < count; i++) {
        if (!NEXT)
            CUR = (OptimizedElement *)helper->OptimizedPIF->Item(i);
        else
            CUR = NEXT;
        NEXT = (OptimizedElement *)helper->OptimizedPIF->Item(i + 1);
        switch (CUR->Operator.ID) {
            // broken !!!
            /*case KEY_NEW:
                if ((NEXT->Operator.ID == KEY_BY_REF) && (CUR->Result_ID == NEXT->OperandRight.ID) && (NEXT->OperandLeft.TYPE == MAY_IGNORE_RESULT)) {
                    if (CUR->Result_ID != helper->JUNK) {
                        CUR->Result_ID = NEXT->OperandLeft.ID;
                        Optimizer_RemoveCode(helper, i + 1);
                        NEXT= NULL;
                        count--;
                    }
                }
                break;*/
            case KEY_OPTIMIZED_IF:
            case KEY_OPTIMIZED_GOTO:
                JUMP = (OptimizedElement *)helper->OptimizedPIF->Item(CUR->OperandReserved.ID);
                if ((JUMP) && (JUMP->Operator.ID == KEY_OPTIMIZED_GOTO)) {
                    CUR->OperandReserved.ID = JUMP->OperandReserved.ID;
                }
                break;
        }
        PREV = CUR;
    }
}

void delete_Optimizer(struct Optimizer *self) {
    if ((PIFOwner->is_buffer) || (!SHIsPooled())) {
        if (self->DATA) {
            delete[] self->DATA;
        }

        if (self->CODE) {
#ifdef NO_MEMALIGN
            delete[] self->CODE;
#else
            for (int i = 0; i < self->codeCount; i++) {
                // call destructor manually
                self->CODE[i].OperandRight_PARSE_DATA.~TinyString();
            }
#ifdef _WIN32
            _aligned_free(self->CODE);
#else
            free(self->CODE);
#endif
#endif
        }
        if (self->PARAMS) {
            for (INTEGER i = 0; i < self->paramCount; i++) {
                if (self->PARAMS [i].COUNT) {
                    delete[] DELTA_UNREF(&self->PARAMS [i], self->PARAMS [i].PARAM_INDEX);
                }
            }
            delete[] self->PARAMS;
        }
    }
    if (self->INTERPRETER) {
        delete_ConceptInterpreter((struct ConceptInterpreter *)self->INTERPRETER);
    }
    free(self);
}

#ifndef DISABLE_CODE_COMPACTION
// Works on the optimized elements, before the runtime code is generated.
// Removes
//   - GOTO instructions that jump to the very next instruction
//   - unreachable instructions (after GOTO / RETURN / THROW up to the next jump target)
// and relocates all the jump targets (IF / GOTO / TRY_CATCH).
// Skipped when debugging / profiling (line stepping needs every instruction).
static void Optimizer_CompactCode(struct OptimizerHelper *helper) {
    if ((!helper->OptimizedPIF) || (helper->PIFOwner->DebugOn) || (helper->PIFOwner->PROFILE_DRIVEN))
        return;

    int count = helper->OptimizedPIF->Count();
    if (count < 2)
        return;

    char *is_target = (char *)calloc(count + 1, 1);
    char *dead      = (char *)calloc(count + 1, 1);
    int  *newpos    = (int *)malloc(sizeof(int) * (count + 1));
    bool ok         = (is_target) && (dead) && (newpos);
    int  removed    = 0;
    int  i;

    // 1. collect jump targets
    for (i = 0; (ok) && (i < count); i++) {
        OptimizedElement *OE = (OptimizedElement *)helper->OptimizedPIF->Item(i);
        if (!OE) {
            ok = false;
            break;
        }
        if (OE->Operator.TYPE != TYPE_OPTIMIZED_KEYWORD)
            continue;
        int id = OE->Operator.ID;
        if ((id == KEY_OPTIMIZED_GOTO) || (id == KEY_OPTIMIZED_IF) || (id == KEY_OPTIMIZED_TRY_CATCH)) {
            int t = OE->OperandReserved.ID;
            if ((t < 0) || (t > count)) {
                ok = false;
                break;
            }
            is_target[t] = 1;
            if (id == KEY_OPTIMIZED_TRY_CATCH) {
                // enclosing catch element (code index)
                int p = OE->OperandLeft.ID;
                if ((p < 0) || (p > count)) {
                    ok = false;
                    break;
                }
                is_target[p] = 1;
            }
        }
    }

    // 2. mark removable instructions
    if (ok) {
        bool reachable = true;
        for (i = 0; i < count; i++) {
            if (is_target[i])
                reachable = true;
            if (!reachable) {
                dead[i] = 1;
                removed++;
                continue;
            }
            OptimizedElement *OE = (OptimizedElement *)helper->OptimizedPIF->Item(i);
            if (OE->Operator.TYPE != TYPE_OPTIMIZED_KEYWORD)
                continue;
            switch (OE->Operator.ID) {
                case KEY_OPTIMIZED_GOTO:
                    if (OE->OperandReserved.ID == i + 1) {
                        dead[i] = 1;
                        removed++;
                    } else
                        reachable = false;
                    break;

                case KEY_OPTIMIZED_RETURN:
                case KEY_OPTIMIZED_THROW:
                    reachable = false;
                    break;
            }
        }
    }

    // 3. relocate targets, then delete
    if ((ok) && (removed)) {
        int k = 0;
        for (i = 0; i < count; i++) {
            newpos[i] = k;
            if (!dead[i])
                k++;
        }
        newpos[count] = k;

        for (i = 0; i < count; i++) {
            if (dead[i])
                continue;
            OptimizedElement *OE = (OptimizedElement *)helper->OptimizedPIF->Item(i);
            if (OE->Operator.TYPE != TYPE_OPTIMIZED_KEYWORD)
                continue;
            int id = OE->Operator.ID;
            if ((id == KEY_OPTIMIZED_GOTO) || (id == KEY_OPTIMIZED_IF) || (id == KEY_OPTIMIZED_TRY_CATCH)) {
                OE->OperandReserved.ID = newpos[OE->OperandReserved.ID];
                if (id == KEY_OPTIMIZED_TRY_CATCH)
                    OE->OperandLeft.ID = newpos[OE->OperandLeft.ID];
            }
        }
        for (i = count - 1; i >= 0; i--) {
            if (dead[i])
                helper->OptimizedPIF->Delete(i);
        }
    }
    free(is_target);
    free(dead);
    free(newpos);
}
#endif

void Optimizer_GenerateIntermediateCode(struct Optimizer *self, PIFAlizator *P, TempVariableManager *TVM) {
    OptimizerHelper *helper = Optimizer_GetHelper(P);
#ifndef DISABLE_CODE_COMPACTION
    Optimizer_CompactCode(helper);
#endif
    self->codeCount  = helper->OptimizedPIF->Count();
    self->dataCount  = helper->VDList->Count();
    self->paramCount = helper->ParameterList->Count();

    if (self->codeCount) {
#ifdef NO_MEMALIGN
        self->CODE = new RuntimeOptimizedElement [self->codeCount];
#else
#ifdef _WIN32
        self->CODE = (RuntimeOptimizedElement *)_aligned_malloc(sizeof(RuntimeOptimizedElement) * self->codeCount, sizeof(void *) * 2);
#else
        if (!posix_memalign((void **)&self->CODE, sizeof(void *) * 2, sizeof(RuntimeOptimizedElement) * self->codeCount))
#endif
        memset(self->CODE, 0, sizeof(RuntimeOptimizedElement) * self->codeCount);
#endif
    }
    if (self->dataCount) {
        self->DATA = new RuntimeVariableDESCRIPTOR [self->dataCount];
    }

    if (self->paramCount) {
        self->PARAMS = new ParamList [self->paramCount];
    } else {
        self->PARAMS = 0;
    }

    RuntimeOptimizedElement *CUR2 = 0;
    OptimizedElement        *CUR  = 0;
    for (INTEGER i = 0; i < self->codeCount; i++) {
        CUR  = (OptimizedElement *)helper->OptimizedPIF->Item(i);
        CUR2 = &self->CODE [i];

        CUR2->Result_ID = CUR->Result_ID;

        CUR2->OperandReserved_ID   = CUR->OperandReserved.ID;
        CUR2->OperandReserved_TYPE = CUR->OperandReserved.TYPE;

        CUR2->Operator_ID               = CUR->Operator.ID;
        CUR2->Operator_DEBUG_INFO_LINE = CUR->Operator._DEBUG_INFO_LINE;

        CUR2->OperandLeft_ID               = CUR->OperandLeft.ID;
        CUR2->OperandRight_ID               = CUR->OperandRight.ID;
        if (CUR->OperandRight._PARSE_DATA.Length()) {
            CUR2->OperandRight_PARSE_DATA = CUR->OperandRight._PARSE_DATA;
        }

        if (CUR->OperandLeft.TYPE == MAY_IGNORE_RESULT)
            CUR2->Operator_FLAGS               = MAY_IGNORE_RESULT;
        else
            CUR2->Operator_FLAGS               = 0;
    }
    helper->OptimizedPIF->Clear();
    // end optimization
    char *data_flags = (char* )malloc((self->dataCount + 1) * sizeof(char));
    if (data_flags)
        memset(data_flags, 0, (self->dataCount + 1) * sizeof(char));

    for (INTEGER j = 0; j < self->dataCount; j++) {
        VariableDESCRIPTOR        *VD  = (VariableDESCRIPTOR *)helper->VDList->Item(j);
        RuntimeVariableDESCRIPTOR *VD2 = &self->DATA [j];
        VD2->BY_REF = VD->BY_REF;
        if (VD->name.Length())
            helper->PIFOwner->RegisterVariableName(self->DATA, VD->name.c_str(), j);

        VD2->nValue = VD->nValue;
        VD2->TYPE   = VD->TYPE;
        VD2->USED   = VD->USED;
        int len = VD->value.Length();
        if ((VD->TYPE == VARIABLE_NUMBER) && (len == 1) && (VD->value.c_str() [0] == '0')) {
            len = 0;
        }
        if (len) {
            VD2->value = VD->value;
        }
    }
    helper->VDList->Clear();
    for (INTEGER k = 0; k < self->paramCount; k++) {
        AnsiList *LocalList     = (AnsiList *)helper->ParameterList->Item(k);
        INTEGER  LocalParaCount = LocalList->Count();
        self->PARAMS [k].COUNT = LocalParaCount;
        if (LocalParaCount) {
            self->PARAMS [k].PARAM_INDEX = (INTEGER *)DELTA_REF(&self->PARAMS [k], new INTEGER [LocalParaCount]);
            for (INTEGER l = 0; l < LocalParaCount; l++) {
                INTEGER ref = (INTEGER)(uintptr_t)LocalList->Item(l);
                DELTA_UNREF(&self->PARAMS [k], self->PARAMS [k].PARAM_INDEX) [l] = ref;
                if ((data_flags) && (ref > 0))
                    data_flags[ref] = 1;
            }
        } else {
            self->PARAMS [k].PARAM_INDEX = 0;
        }
    }

    for (INTEGER i = 0; i < self->codeCount; i++) {
        RuntimeOptimizedElement *OE = &self->CODE[i];
        // optimize delete arr[key] (remove element from array)
        if ((i) && (OE->Operator_ID == KEY_DELETE)) {
            RuntimeOptimizedElement *PREV = &self->CODE[i - 1];
            if ((PREV->Operator_ID == KEY_INDEX_OPEN) && (PREV->Result_ID == OE->OperandLeft_ID)) {
                // origin array
                OE->OperandRight_ID = PREV->OperandRight_ID;
                OE->OperandReserved_ID = PREV->OperandLeft_ID;
                OE->OperandReserved_TYPE = TYPE_VARIABLE;
            }
        } else
        if ((OE->Operator_ID == KEY_SEL) && (!OE->OperandReserved_ID) && (!OE->Operator_FLAGS)) {
            // no parameters
            if ((data_flags) && (!data_flags[OE->Result_ID]) && (!TVM->reused(OE->Result_ID)) && (i < self->codeCount - 1)) {
                RuntimeOptimizedElement *NEXT = &self->CODE[i + 1];
                if (NEXT->OperandLeft_ID == OE->Result_ID) {
                    switch (NEXT->Operator_ID) {
                        case KEY_SEL:
                        case KEY_NOT:
                        case KEY_SUM:
                        case KEY_COM:
                        case KEY_NEG:
                        case KEY_POZ:
                        case KEY_DIV:
                        case KEY_REM:
                        case KEY_MUL:
                        case KEY_SHL:
                        case KEY_SHR:
                        case KEY_LES:
                        case KEY_LEQ:
                        case KEY_GRE:
                        case KEY_GEQ:
                        case KEY_EQU:
                        case KEY_NEQ:
                        case KEY_AND:
                        case KEY_XOR:
                        case KEY_OR:
                        case KEY_BAN:
                        case KEY_BOR:
                        case KEY_CND_NULL:
                            // need to check if used in parameter lists
                            OE->Operator_FLAGS = MAY_COPY_RESULT;
                    }
                } else
                if (NEXT->OperandRight_ID == OE->Result_ID) {
                    switch (NEXT->Operator_ID) {
                        case KEY_OPTIMIZED_IF:
                        case KEY_OPTIMIZED_ECHO:
                        case KEY_DIV:
                        case KEY_REM:
                        case KEY_MUL:
                        case KEY_SUM:
                        case KEY_DIF:
                        case KEY_SHL:
                        case KEY_SHR:
                        case KEY_LES:
                        case KEY_LEQ:
                        case KEY_GRE:
                        case KEY_GEQ:
                        case KEY_EQU:
                        case KEY_NEQ:
                        case KEY_AND:
                        case KEY_XOR:
                        case KEY_OR:
                        case KEY_BAN:
                        case KEY_BOR:
                        case KEY_CND_NULL:
                        case KEY_ASG:
                        case KEY_BY_REF:
                        case KEY_ASU:
                        case KEY_ADI:
                        case KEY_ADV:
                        case KEY_ARE:
                        case KEY_AMU:
                        case KEY_AAN:
                        case KEY_AXO:
                        case KEY_AOR:
                        case KEY_ASL:
                        case KEY_ASR:
                            OE->Operator_FLAGS = MAY_COPY_RESULT;
                    }
                }
            } 
        }
        // optimize IF .. GOTO to GOTO
        if (((OE->Operator_ID == KEY_OPTIMIZED_IF) || (OE->Operator_ID == KEY_OPTIMIZED_GOTO)) && (OE->OperandReserved_ID < self->codeCount)) {
            RuntimeOptimizedElement *OE2 = &self->CODE[OE->OperandReserved_ID];
            while (OE2->Operator_ID == KEY_OPTIMIZED_GOTO) {
                OE->OperandReserved_ID = OE2->OperandReserved_ID;
                if (OE2->OperandReserved_ID >= self->codeCount)
                    break;
                OE2 = &self->CODE[OE2->OperandReserved_ID];
            }
        }
    }
    free(data_flags);
    helper->ParameterList->Clear();
    helper->PIFList->Clear();
}

#ifdef PRINT_DEBUG_INFO
AnsiString Optimizer_DEBUG_INFO(struct Optimizer *self) {
    AnsiString res;

    OptimizerHelper *helper = Optimizer_GetHelper(PIFOwner);
    res += "------------ Optimized expressions ----------------------------------------\n";
    int count = helper->OptimizedPIF->Count();
    if (!count)
        count = self->codeCount;

    for (INTEGER i = 0; i < count; i++) {
        if (self->CODE) {
            RuntimeOptimizedElement *OE = &self->CODE[i];
            res += AnsiString(i) + AnsiString(". ") +
                   AnsiString("(ID: ") + AnsiString(OE->Result_ID) +
                   AnsiString(")\t=> ") +
                   AnsiString("(ID: ") + AnsiString(OE->Operator_ID) +
                   AnsiString(") '") + GetKeyWord(OE->Operator_ID) +

                   AnsiString("' (LP: ") + "OPTIMIZED OUT/" + AnsiString(OE->OperandLeft_ID) +
                   AnsiString(" RP: ") + OE->OperandRight_PARSE_DATA.c_str() + "/" + AnsiString(OE->OperandRight_ID) +

                   AnsiString(") GO:") + AnsiString(OE->OperandReserved_ID) +
                   AnsiString("\n");
        } else {
            OptimizedElement *OE = (OptimizedElement *)helper->OptimizedPIF->Item(i);
            res += AnsiString(i) + AnsiString(". ") +
                   AnsiString("(ID: ") + AnsiString(OE->Result_ID) +
                   AnsiString(")\t=> ") +
                   AnsiString("(ID: ") + AnsiString(OE->Operator.ID) +
                   AnsiString(" TYPE:") + AnsiString((int)OE->Operator.TYPE) +
                   AnsiString(") '") + GetKeyWord(OE->Operator.ID) +

                   AnsiString("' (LP: ") + OE->OperandLeft._PARSE_DATA.c_str() + "/" + AnsiString(OE->OperandLeft.ID) +
                   AnsiString(" RP: ") + OE->OperandRight._PARSE_DATA.c_str() + "/" + AnsiString(OE->OperandRight.ID) +

                   AnsiString(") GO:") + AnsiString(OE->OperandReserved.ID) +
                   AnsiString("\n");
        }
    }
    return res;
}
#endif

int Optimizer_Serialize(struct Optimizer *self, PIFAlizator *PIFOwner, FILE *out, bool is_lib, int version) {
    int i;

    concept_fwrite_int(&self->dataCount, sizeof(self->dataCount), 1, out);
    int ccount = PIFOwner->ClassList->Count();

    RuntimeVariableDESCRIPTOR *DATA = self->DATA;
    if (DATA[0].USED == -1)
        DATA[0].nValue = 0xBAD;

    SERIALIZE_VAR_DESCRIPTOR((&DATA [0]), out);

    for (i = 1; i < self->dataCount; i++) {
        if ((DATA [i].TYPE < 0) && ((DATA [i].nValue < 0) || (DATA [i].nValue > ccount))) {
            if (((DATA [i].TYPE != -VARIABLE_ARRAY) || ((((unsigned short)DATA [i].nValue) & 0xFF) != VARIABLE_NUMBER)) &&
                (DATA [i].TYPE != -VARIABLE_NUMBER) && (DATA [i].TYPE != -VARIABLE_STRING)) {
                DATA [i].nValue = 0;
                DATA [i].TYPE  *= -1;
            }
        }

        SERIALIZE_VAR_DESCRIPTOR((&DATA [i]), out);
    }

    concept_fwrite_int(&self->paramCount, sizeof(self->paramCount), 1, out);
    for (i = 0; i < self->paramCount; i++) {
        SERIALIZE_PARAM_LIST((&self->PARAMS [i]), out);
    }

    concept_fwrite_int(&self->codeCount, sizeof(self->codeCount), 1, out);
    for (i = 0; i < self->codeCount; i++) {
        switch (version) {
            case 2:
                SERIALIZE_OPTIMIZEDv3((&self->CODE [i]), out);
                break;
            case 1:
                SERIALIZE_OPTIMIZEDv2((&self->CODE [i]), out);
                break;
            default:
                SERIALIZE_OPTIMIZED((&self->CODE [i]), out);
                break;
        }
    }

    return 0;
}

int Optimizer_ComputeSharedSize(concept_FILE *in, int version) {
    int     size = 0;
    INTEGER dataCount;
    INTEGER codeCount;

    FREAD_INT_FAIL(&dataCount, sizeof(dataCount), 1, in);

    // both pointers and actual structures
    size += dataCount * sizeof(RuntimeVariableDESCRIPTOR);

#ifdef ARM_ADJUST_SIZE
    size = ARM_ADJUST_SIZE(size);
#endif
    for (int i = 0; i < dataCount; i++) {
        RuntimeVariableDESCRIPTOR VD;
        UNSERIALIZE_VAR_DESCRIPTOR_SIZE((&VD), in);

        int vd_size = VD.value.Size();
        if (vd_size) {
#ifdef ARM_ADJUST_SIZE
            size += ARM_ADJUST_SIZE(vd_size + 1);
#else
            size += vd_size + 1;
#endif
        }
    }

    INTEGER paramCount;
    FREAD_INT_FAIL(&paramCount, sizeof(paramCount), 1, in);

    // already multiple of 4
    size += ARM_ADJUST_SIZE(paramCount * sizeof(ParamList));

    for (int i = 0; i < paramCount; i++) {
        ParamList PL;
        PL.COUNT       = 0;
        PL.PARAM_INDEX = 0;
        UNSERIALIZE_PARAM_LIST_SIZE((&PL), in);
        size += ARM_ADJUST_SIZE(PL.COUNT * sizeof(INTEGER));
    }

    FREAD_INT_FAIL(&codeCount, sizeof(codeCount), 1, in);

#ifdef ARM_ADJUST_SIZE
    size += ARM_ADJUST_SIZE(codeCount * sizeof(RuntimeOptimizedElement));
#else
    size += codeCount * sizeof(RuntimeOptimizedElement);
#endif

    for (int i = 0; i < codeCount; i++) {
        // to do !
        RuntimeOptimizedElement OE;
        switch (version) {
            case 2:
                UNSERIALIZE_OPTIMIZEDv3((&OE), in, false);
                break;
            case 1:
                UNSERIALIZE_OPTIMIZEDv2((&OE), in, false);
                break;
            default:
                UNSERIALIZE_OPTIMIZED((&OE), in, false);
                break;
        }
        int len = OE.OperandRight_PARSE_DATA.Length();
        if (len) {
#ifdef ARM_ADJUST_SIZE
            size += ARM_ADJUST_SIZE(len + 1);
#else
            size += len + 1;
#endif
        }
    }
    return size;
}

int Optimizer_Unserialize(struct Optimizer *self, PIFAlizator *PIFOwner, concept_FILE *in, AnsiList *ModuleList, bool is_lib, int *ClassNames, int *Relocation, int version) {
    int         i;
    signed char is_pooled  = PIFOwner->is_buffer ? 0 : (signed char)SHIsPooled();
    bool        is_created = PIFOwner->is_buffer ? 0 : SHIsCreated();

    if (!concept_fread_int(&self->dataCount, sizeof(self->dataCount), 1, in)) {
        return -1;
    }
    if (self->dataCount > 0) {
        if (is_pooled) {
            self->DATA = (RuntimeVariableDESCRIPTOR *)SHAlloc(sizeof(RuntimeVariableDESCRIPTOR) * self->dataCount);
        } else {
            self->DATA = new RuntimeVariableDESCRIPTOR [self->dataCount];
        }
    }
    if ((is_pooled) && (!is_created)) {
        RuntimeVariableDESCRIPTOR VD2;
        RuntimeVariableDESCRIPTOR *VD = &VD2;
        for (i = 0; i < self->dataCount; i++) {
            // dummy !
            UNSERIALIZE_VAR_DESCRIPTOR(VD, in, -1);
        }
    } else {
        RuntimeVariableDESCRIPTOR *VD;
#ifdef USE_JIT
        RuntimeVariableDESCRIPTOR *VD = &self->DATA [0];
        UNSERIALIZE_VAR_DESCRIPTOR(VD, in, is_pooled);
        if (VD->nValue == 0xBAD)
            VD->USED = -1;
        else
            VD->USED = 1;
#endif

#ifdef USE_JIT
        for (i = 1; i < self->dataCount; i++) {
#else
        for (i = 0; i < self->dataCount; i++) {
#endif
            VD       = &self->DATA [i];
            VD->USED = 1;
            UNSERIALIZE_VAR_DESCRIPTOR(VD, in, is_pooled);
        }
    }

    if (!concept_fread_int(&self->paramCount, sizeof(self->paramCount), 1, in)) {
        return -1;
    }

    if (self->paramCount) {
        if (is_pooled) {
            self->PARAMS = (ParamList *)SHAlloc(sizeof(ParamList) * self->paramCount);
        } else {
            self->PARAMS = new ParamList [self->paramCount];
        }
    } else {
        self->PARAMS = 0;
    }

    if ((is_pooled) && (!is_created)) {
        for (i = 0; i < self->paramCount; i++) {
            ParamList PL;
            PL.COUNT       = 0;
            PL.PARAM_INDEX = 0;
            UNSERIALIZE_PARAM_LIST_SIZE((&PL), in);
            if (PL.COUNT) {
                SHAlloc(sizeof(INTEGER) * PL.COUNT);
            }
        }
    } else {
        for (i = 0; i < self->paramCount; i++) {
            ParamList *PL = &self->PARAMS [i];
            PL->COUNT       = 0;
            PL->PARAM_INDEX = 0;
            UNSERIALIZE_PARAM_LIST(PL, in, is_pooled);
        }
    }

    if (!concept_fread_int(&self->codeCount, sizeof(self->codeCount), 1, in)) {
        return -1;
    }

    if (self->codeCount > 0) {
        if (is_pooled) {
            self->CODE = (RuntimeOptimizedElement *)SHAlloc(sizeof(RuntimeOptimizedElement) * self->codeCount);
        } else {
#ifdef NO_MEMALIGN
            self->CODE = new RuntimeOptimizedElement [self->codeCount];
#else
#ifdef _WIN32
        #ifdef __SIZEOF_POINTER__
            self->CODE = (RuntimeOptimizedElement *)_aligned_malloc(sizeof(RuntimeOptimizedElement) * self->codeCount, __SIZEOF_POINTER__);
        #else
            self->CODE = (RuntimeOptimizedElement *)_aligned_malloc(sizeof(RuntimeOptimizedElement) * self->codeCount, 4);
        #endif
#else
        #ifdef __SIZEOF_POINTER__
            if (!posix_memalign((void **)&self->CODE, __SIZEOF_POINTER__, sizeof(RuntimeOptimizedElement) * self->codeCount))
        #else
            if (!posix_memalign((void **)&self->CODE, 8, sizeof(RuntimeOptimizedElement) * self->codeCount))
        #endif
#endif
            memset(self->CODE, 0, sizeof(RuntimeOptimizedElement) * self->codeCount);
#endif
        }
    }
    OptimizerHelper *helper = Optimizer_GetHelper(PIFOwner);
    //ADDED RECENTLY !===//
    if (helper->OptimizedPIF) {
        delete helper->OptimizedPIF;
        helper->OptimizedPIF = 0;
    }
    if (helper->ParameterList) {
        delete helper->ParameterList;
        helper->ParameterList = 0;
    }
    //=====================//
    RuntimeOptimizedElement *OE;
    if ((is_pooled) && (!is_created)) {
        RuntimeOptimizedElement OE2;
        OE = &OE2;
        for (i = 0; i < self->codeCount; i++) {
            switch (version) {
                case 2:
                    UNSERIALIZE_OPTIMIZEDv3(OE, in, -1);
                    break;
                case 1:
                    UNSERIALIZE_OPTIMIZEDv2(OE, in, -1);
                    break;
                default:
                    UNSERIALIZE_OPTIMIZED(OE, in, -1);
            }
            if (OE->Operator_ID == KEY_DLL_CALL) {
                if (OE->OperandLeft_ID == STATIC_CLASS_DLL) {
                    const char *funname = self->CODE [i].OperandRight_PARSE_DATA.c_str();

                    int l_res = PIFOwner->LinkStatic(funname);
                    if (!l_res)
                        PIFOwner->Errors.Add(new AnsiException(ERR870, 0, 870, OE->OperandRight_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                }
            }
        }
    } else {
        for (i = 0; i < self->codeCount; i++) {
            //=======================//
            OE = &self->CODE [i];
            switch (version) {
                case 2:
                    UNSERIALIZE_OPTIMIZEDv3(OE, in, is_pooled);
                    break;
                case 1:
                    UNSERIALIZE_OPTIMIZEDv2(OE, in, is_pooled);
                    break;
                default:
                    UNSERIALIZE_OPTIMIZED(OE, in, is_pooled);
                    break;
            }
            //=====================//
            if (OE->Operator_ID == KEY_DLL_CALL) {
                if (OE->OperandLeft_ID == STATIC_CLASS_DLL) {
                    OE->OperandRight_ID = PIFOwner->LinkStatic(OE->OperandRight_PARSE_DATA.c_str());
                    if (!OE->OperandRight_ID) {
                        PIFOwner->Errors.Add(new AnsiException(ERR870, 0, 870, OE->OperandRight_PARSE_DATA, helper->_DEBUG_INFO_FILENAME, helper->_CLASS->NAME, helper->_MEMBER->NAME), DATA_EXCEPTION);
                    }
                } else
                if ((is_lib) && (OE->OperandLeft_ID > 0)) {
                    int newID = ClassNames [OE->OperandLeft_ID - 1] + 1;
                    if (!newID) {
                        int delta = 1;
                        for (int k = OE->OperandLeft_ID - 2; k >= 0; k--) {
                            delta++;
                            if (ClassNames [k] > -1) {
                                newID = ClassNames [k] + delta;
                                break;
                            }
                        }
                    }
                    OE->OperandLeft_ID = newID;

                    OE->OperandRight_ID = Relocation [OE->OperandRight_ID - 1] + 1;
                }
            } else
            if (is_lib) {
                if (OE->Operator_ID == KEY_SEL) {
                    OE->OperandRight_ID = Relocation [OE->OperandRight_ID - 1] + 1;
                } else
                if ((OE->Operator_ID == KEY_NEW) && (OE->OperandLeft_ID > 0)) {
                    int newID = ClassNames [OE->OperandLeft_ID - 1] + 1;
                    if (!newID) {
                        int delta = 1;
                        for (int k = OE->OperandLeft_ID - 2; k >= 0; k--) {
                            delta++;
                            if (ClassNames [k] > -1) {
                                newID = ClassNames [k] + delta;
                                break;
                            }
                        }
                    }
                    OE->OperandLeft_ID = newID;
                }
            }
        }
    }
    return 0;
}

void Optimizer_AddProfilerCode(OptimizerHelper *helper, int code) {
    if (!helper->PIFOwner->PROFILE_DRIVEN_ID)
        helper->PIFOwner->PROFILE_DRIVEN_ID = helper->PIFOwner->LinkStatic(helper->PIFOwner->PROFILE_DRIVEN);
    if (helper->PIFOwner->PROFILE_DRIVEN_ID) {
        VariableDESCRIPTOR *VD = new VariableDESCRIPTOR;
        VD->BY_REF = 0;
        VD->value  = NULL_STRING;
        VD->nValue = 0;
        VD->USED   = -2;
        VD->TYPE   = VARIABLE_NUMBER;
        helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);

        OptimizedElement *OEProfiler = new OptimizedElement;

        OEProfiler->Operator.ID               = KEY_DLL_CALL;
        OEProfiler->Operator.TYPE             = TYPE_OPERATOR;
        OEProfiler->Operator._DEBUG_INFO_LINE = 0;

        OEProfiler->OperandLeft.ID               = STATIC_CLASS_DLL;
        OEProfiler->OperandLeft.TYPE             = TYPE_CLASS;
        OEProfiler->OperandLeft._DEBUG_INFO_LINE = 0;
        OEProfiler->OperandLeft._HASH_DATA       = 0;
        OEProfiler->OperandLeft._PARSE_DATA      = "LIBRARY";

        OEProfiler->OperandRight.ID               = helper->PIFOwner->PROFILE_DRIVEN_ID;
        OEProfiler->OperandRight.TYPE             = TYPE_METHOD;
        OEProfiler->OperandRight._DEBUG_INFO_LINE = 0;
        OEProfiler->OperandRight._HASH_DATA       = 0;
        OEProfiler->OperandRight._PARSE_DATA      = helper->PIFOwner->PROFILE_DRIVEN;

        OEProfiler->Result_ID = helper->VDList->Count();

        int start_param = helper->VDList->Count();

        VD         = new VariableDESCRIPTOR;
        VD->BY_REF = 0;
        VD->value  = code;
        VD->nValue = code;
        VD->USED   = 1;
        VD->TYPE   = VARIABLE_NUMBER;
        helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);

        VD         = new VariableDESCRIPTOR;
        VD->BY_REF = 0;
        VD->value  = helper->_CLASS->NAME.c_str();
        VD->nValue = 0;
        VD->USED   = 1;
        VD->TYPE   = VARIABLE_STRING;
        helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);

        VD         = new VariableDESCRIPTOR;
        VD->BY_REF = 0;
        VD->value  = helper->_MEMBER->NAME;
        VD->nValue = 0;
        VD->USED   = 1;
        VD->TYPE   = VARIABLE_STRING;
        helper->VDList->Add(VD, DATA_VAR_DESCRIPTOR);

        AnsiList *PL = new AnsiList(false);

        start_param++;
        PL->Add((void *)(intptr_t)start_param, DATA_32_BIT);

        start_param++;
        PL->Add((void *)(intptr_t)start_param, DATA_32_BIT);

        start_param++;
        PL->Add((void *)(intptr_t)start_param, DATA_32_BIT);

        helper->ParameterList->Add(PL, DATA_LIST);

        OEProfiler->OperandReserved.ID   = helper->ParameterList->Count();
        OEProfiler->OperandReserved.TYPE = TYPE_PARAM_LIST;

        helper->OptimizedPIF->Add(OEProfiler, DATA_OPTIMIZED_ELEMENT);
    }
}
