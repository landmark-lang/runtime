#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

lmk_TypeTable* lmk_table_init(uint64_t capacity) {
	lmk_TypeTable* table = malloc(sizeof(lmk_TypeTable));
	table->capacity = capacity;
	table->length = 0;
	table->types = calloc(capacity, sizeof(std_lmk_string*));
	return table;
}

void lmk_table_set(lmk_TypeTable* table, int position, std_lmk_string* type) {
	if(position > table->capacity) {
		printf("Type table overflow!!!\n");
		return;
	}

	// Push this up top.
	table->types[position] = type;
}

void lmk_table_deallocate(lmk_TypeTable* table) {
	free(table->types);
	free(table);
}

std_lmk_string* lmk_typeOf(int id) {
	if(typeTable->length > typeTable->capacity) {
		void* lifetime = null;
		lmk_runtime_panic(new_String("Type table overflow!!!"));
	}

	return typeTable->types[id];
}
