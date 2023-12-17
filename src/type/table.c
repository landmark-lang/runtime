#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

lmk_TypeTable* $typeTable = null;

lmk_TypeTable* lmk_table_init(uint64_t capacity) {
	lmk_TypeTable* table = malloc(sizeof(lmk_TypeTable));
	table->capacity = capacity;
	table->length = 0;
	table->types = calloc(capacity, sizeof(LmkType));
	return table;
}

void lmk_table_set(lmk_TypeTable* table, int position, LmkType* type) {
	if(position > table->capacity) {
		lmk_runtime_panic((uint8_t*)"Unable to proceed");
		return;
	}

	// Push this up top.
	table->types[position] = *type;
}

void lmk_table_deallocate(lmk_TypeTable* table) {
	free(table->types);
	free(table);
}

LmkType* lmk_type_init(const char* alias, int length, int code) {
	LmkType* type = (LmkType*)malloc(sizeof(LmkType));

	// Set the fields aright.
	type->id = code;
	type->length = length;
	type->name = (char*)alias;

	// Return this type.
	return type;
}

char* lmk_typeOf(uint64_t id) {
	if($typeTable->length > $typeTable->capacity) {
		lmk_runtime_panic((uint8_t*)"Type table overflow!!!");
	}

	return $typeTable->types[id].name;
}
