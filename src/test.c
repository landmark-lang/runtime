#include <lmk/const.h>
#include <lmk/console.h>

lmk_TypeTable* typeTable;

int main(int argc, char** args) {
    // Make the lifetime first.
    lmk_ObjectLifetime* lifetime = lmk_lifetime_init();

    // Initialize the typeTable.
    typeTable = lmk_table_init(1024);
    printf("%s", args[0]);

    // This is fair enough.
    lmk_table_set(typeTable, 0, lmk_str_init(lifetime, 0, "std::lmk::base::string", -1));
    lmk_table_set(typeTable, 1, lmk_str_init(lifetime, 0, "std::lmk::base::int32", -1));

    // Push this away too.
    std_lmk_string* str = lmk_str_init(lifetime, 0, null, 32);
    lmk_str_push(str, 1);
    lmk_str_push(str, 1);

    // Deallocate this at the end of everything.
    lmk_lifetime_deallocate(lifetime);
    lmk_table_deallocate(typeTable);

    // This is the exit code.
    return 0;
}

