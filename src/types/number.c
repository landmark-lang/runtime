/* Keep decimal conversion independent of the application's locale.
 * No process-wide locale changes can race a worker or an embedding host. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <lmk/values.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __APPLE__
#include <xlocale.h>
#endif

static locale_t numeric_locale(void) {
    locale_t locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!locale) lm_fail("Cannot create numeric locale");
    return locale;
}

lmk_String lm_float(double value) {
    char data[64];
    locale_t locale = numeric_locale();
    locale_t previous = uselocale(locale);
    if (!previous) lm_fail("Cannot select numeric locale");
    int n = snprintf(data, sizeof data, "%.17g", value);
    if (!uselocale(previous)) lm_fail("Cannot restore numeric locale");
    freelocale(locale);
    if (n < 0 || (size_t)n >= sizeof data) lm_fail("Number formatting failed");
    return lm_text(data, (size_t)n);
}

double lm_parse_decimal(lmk_String input) {
    if (!input.length) return NAN;
    // Exclude whitespace, special values, hex floats and embedded NUL.
    // strtod_l then checks decimal grammar and the exact end pointer.
    bool nonzero = false, exponent = false;
    for (size_t i = 0; i < input.length; i++) {
        uint8_t c = input.data[i];
        if (c == 'e' || c == 'E') exponent = true;
        else if (c >= '0' && c <= '9') nonzero |= !exponent && c != '0';
        else if (c != '.' && c != '-' && c != '+') return NAN;
    }
    if (input.capacity <= input.length || input.data[input.length])
        input = lm_text((const char *)input.data, input.length);
    locale_t locale = numeric_locale();
    char *end;
    double value = strtod_l((const char *)input.data, &end, locale);
    freelocale(locale);
    // Keep representable subnormals, even on systems that set ERANGE.
    if (end != (char *)input.data + input.length || !isfinite(value) ||
        (value == 0 && nonzero)) return NAN;
    return value;
}
