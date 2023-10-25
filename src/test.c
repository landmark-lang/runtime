#include <lmk/const.h>
#include <lmk/console.h>

lmk_TypeTable* typeTable;

int main(int argc, char** args) {
    typeTable = lmk_table_init(1024);
    printf("%s", args[0]);
    return 0;
}

