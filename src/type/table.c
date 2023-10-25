#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

lmk_TypeTable* lmk_table_init(uint64_t capacity) {
	lmk_TypeTable* table = malloc(sizeof(lmk_TypeTable));
	table->capacity = capacity;
	table->length = 0;
	table->types = calloc(capacity, sizeof(std_lmk_String*));
	return table;
}

void lmk_table_push(lmk_TypeTable* table, std_lmk_String* type) {
	if(table->length > table->capacity) {
		printf("Type table overflow!!!\n");
		return;
	}

	// Push this up top.
	table->types[table->length++] = type;
}