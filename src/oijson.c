#include "oijson.h"

#define OIJSON_NULLCHAR ((const char*)0)
#define OIJSON_INVALID ((oijson) { .buffer = OIJSON_NULLCHAR, .size = 0, .type = oijson_type_invalid })
#define OIJSON_STEP_ITR() do { itr++; if (!(*size)) { oijson_internal_error_set("unexpected end of json string"); return OIJSON_NULLCHAR; } (*size)--; } while(0)
#define OIJSON_CHECK_ITR() do { if(!itr || !(*size)) { oijson_internal_error_set("unexpected end of json string"); return OIJSON_NULLCHAR; } } while(0)

static char oijson_internal_error[128] = "";

static void oijson_internal_error_set(const char* message) {
    int i = 0;
    while (i < 127) {
        if (!(*message)) {
            break;
        }
        oijson_internal_error[i] = *message;
        message++;
        i++;
    }
    oijson_internal_error[i] = '\0';
}

const char* oijson_error(void) {
    return oijson_internal_error;
}

static int oijson_internal_is_whitespace(const char c) {
    switch (c) {
        case ' ':
        case '\n':
        case '\r':
        case '\t':
            return 1;
    }
    return 0;
}

static int oijson_internal_is_digit(const char c) {
    return c >= '0' && c <= '9';
}

static int oijson_internal_is_hex_digit(const char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||(c >= 'a' && c <= 'f');
}

static int oijson_internal_utf8_to_codepoint(const unsigned char* utf8, unsigned int size, unsigned long* out, unsigned int* out_byte_count) {
    unsigned int byte_count = 0;
    if (utf8[0] & (1 << 7)) {
        for (unsigned int i = 0; i < 5; i++) {
            unsigned char mask = (unsigned char)(1u << (7u - i));
            if (!(utf8[0] & mask)) {
                break;
            }
            byte_count++;
        }
        if (byte_count == 1 || byte_count > 4) {
            oijson_internal_error_set("invalid utf-8");
            return 0;
        }
    }
    else {
        *out = utf8[0];
        if (out_byte_count) {
            *out_byte_count = 1;
        }
        return 1;
    }

    if (size < byte_count) {
        oijson_internal_error_set("invalid utf-8");
        return 0;
    }

    *out = 0;
    for (unsigned int i = 1; i < byte_count; i++) {
        unsigned char c = utf8[byte_count - i];
        if ((c & 0xc0) != 0x80) {
            oijson_internal_error_set("invalid utf-8");
            return 0;
        }

        unsigned long relevant = c & 0x3f;
        *out |= (relevant << (6 * (i - 1)));
    }

    {
        unsigned char c = utf8[0];
        unsigned char b1_mask[] = { 0x1f, 0xf, 0x7 };

        unsigned long relevant = c & b1_mask[byte_count - 2];
        *out |= (relevant << ((byte_count - 1) * 6));
    }

    if (out_byte_count) {
        *out_byte_count = byte_count;
    }
    return 1;
}

static int oijson_internal_validate_utf8(const char* itr, unsigned int size, unsigned int* out_byte_count) {
    if (!itr || !size) {
        oijson_internal_error_set("invalid utf-8");
        return 0;
    }

    unsigned long codepoint;
    unsigned int byte_count;
    if (!oijson_internal_utf8_to_codepoint((const unsigned char*)itr, size, &codepoint, &byte_count)) {
        oijson_internal_error_set("invalid utf-8");
        return 0;
    }

    // Decoded codepoint might be invalid, so we check for overlong.
    unsigned int min_values[] = { 0, 0x80, 0x800, 0x10000 };
    if (codepoint < min_values[byte_count - 1]) {
        oijson_internal_error_set("invalid utf-8");
        return 0;
    }

    if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
        oijson_internal_error_set("invalid utf-8");
        return 0;
    }

    if (out_byte_count) {
        *out_byte_count = byte_count;
    }

    return 1;
}

static const char* oijson_internal_consume_utf8(const char* itr, unsigned int* size) {
    unsigned int byte_count;
    if (!oijson_internal_validate_utf8(itr, *size, &byte_count)) {
        return OIJSON_NULLCHAR;
    }
    itr += byte_count;
    *size -= byte_count;
    return itr;
}

static const char* oijson_internal_consume_whitespace(const char* itr, unsigned int* size) {
    OIJSON_CHECK_ITR();
    while (*size && oijson_internal_is_whitespace(*itr)) {
        OIJSON_STEP_ITR();
    }
    return *size ? itr : OIJSON_NULLCHAR;
}

static const char* oijson_internal_consume_keyword(const char* itr, unsigned int* size, const char* keyword) {
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();
    while(*size && *keyword && *itr == *keyword) {
        keyword++;
        OIJSON_STEP_ITR();
    }
    return *keyword ? OIJSON_NULLCHAR : itr;
}

static const char* oijson_internal_consume_true(const char* itr, unsigned int* size) {
    return oijson_internal_consume_keyword(itr, size, "true");
}

static const char* oijson_internal_consume_false(const char* itr, unsigned int* size) {
    return oijson_internal_consume_keyword(itr, size, "false");
}

static const char* oijson_internal_consume_null(const char* itr, unsigned int* size) {
    return oijson_internal_consume_keyword(itr, size, "null");
}

static int oijson_internal_pre_truncate(char** buffer_ptr, unsigned int* buffer_size_ptr) {
    if (*buffer_size_ptr) {
        (*buffer_size_ptr)--;
        (*buffer_ptr)[*buffer_size_ptr] = '\0';
        return 1;
    }
    oijson_internal_error_set("buffer too small");
    return 0;
}

static int oijson_internal_push_char(char** buffer_ptr, unsigned int* buffer_size_ptr, char c) {
    if (*buffer_size_ptr) {
        **buffer_ptr = c;
        (*buffer_ptr)++;
        (*buffer_size_ptr)--;
        return 1;
    }
    oijson_internal_error_set("buffer too small");
    return 0;
}

static int oijson_internal_utf16_to_codepoint(unsigned char utf16[4], unsigned long* out) {
    if (utf16[0] || utf16[1]) {
        if ((utf16[0] & 0xfc) != 0xd8 || (utf16[2] & 0xfc) != 0xdc) {//invalid surrogate pair
            oijson_internal_error_set("invalid escaped unicode");
            return 0;
        }
    }
    else if (utf16[2] >= 0xd8 && utf16[2] < 0xe0) {// invalid codepoint range
        oijson_internal_error_set("invalid escaped unicode");
        return 0;
    }

    *out = 0;
    int shift = 0;
    for (int i = 1; i >= 0; i--) {
        for (int j = 0; j < 8; j++) {
            *out |= (unsigned int)(((utf16[i * 2 + 1] >> j) & 1) << shift);
            shift++;
        }
        for (int j = 0; j < 2; j++) {
            *out |= (unsigned int)(((utf16[i * 2] >> j) & 1) << shift);
            shift++;
        }
    }
    if (utf16[0]) {
        *out += 0x10000;
    }
    return 1;
}

static int oijson_internal_unicode_to_utf8(char** buffer_ptr, unsigned int* buffer_size_ptr, unsigned long codepoint) {
    int required_bits = 0;
    for(int i = 0; i < (int)(sizeof(unsigned long) * 8); i++) {
        if((codepoint >> i) & 1) {
            required_bits = i + 1;
        }
    }

    unsigned int required_bytes = required_bits <= 7 ? 1 : (required_bits <= 11 ? 2 : (required_bits <= 16 ? 3 : 4));
    if (*buffer_size_ptr < (unsigned int)required_bytes) {
        oijson_internal_error_set("buffer too small");
        return 0;
    }

    unsigned int shift = 0;
    for(int i = (int)required_bytes - 1; i >= 0; i--) {
        char* byte_ptr = *buffer_ptr + i;
        *byte_ptr = 0;
        if(required_bytes > 1) {// set initial string bits
            if (i == 0) {
                for(unsigned int b = 0; b < (unsigned int)required_bytes; b++) {
                    *byte_ptr |= 1 << (7 - b);
                }
            }
            else {// set continuation bits
                *byte_ptr |= 1 << 7;
            }
        }

        unsigned int num_bits = required_bytes == 1 ? 7 : (i == 0 ? 7 - required_bytes : 6);
        for(unsigned int b = 0; b < num_bits; b++) {
            *byte_ptr |= (((codepoint >> shift) & 1) << b);
            shift++;
        }
    }
    (*buffer_ptr) += required_bytes;
    *buffer_size_ptr -= required_bytes;
    return 1;
}

static char oijson_internal_hex_value(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return (c - 'A') + 10;
    }
    return (c - 'a') + 10;
}

static int escaped_unicode_to_bytes(const char** itr_ptr, unsigned int* size_ptr, unsigned char* bytes, int offset) {
    for (int i = offset * 2; i < (offset * 2) + 4; i++) {
        if (i % 2 == 0) {
            bytes[i / 2] = 0;
        }

        if (!(*size_ptr) || !oijson_internal_is_hex_digit(**itr_ptr)) {
            return 0;
        }
        char v = oijson_internal_hex_value(**itr_ptr);
        if ((i % 2) == 0) {
            v <<= 4;
        }
        bytes[i / 2] |= v;
        (*size_ptr)--;
        (*itr_ptr)++;
    }
    return 1;
}

static const char* oijson_internal_parse_char(const char* itr, unsigned int* size, char** out_ptr, unsigned int* out_size_ptr) {
    OIJSON_CHECK_ITR();
    unsigned int byte_count;
    if (!oijson_internal_validate_utf8(itr, *size, &byte_count)) {
        return OIJSON_NULLCHAR;
    }

    const char escape_table[][2] = {
        { '\"', '\"' },
        { '\\', '\\' },
        { '/', '/' },
        { 'b', '\b' },
        { 'f', '\f' },
        { 'n', '\n' },
        { 'r', '\r' },
        { 't', '\t' },
    };
    int escape_table_len = sizeof(escape_table) / sizeof(escape_table[0]);

    switch (*itr) {
        case '\\':// escaped character
            OIJSON_STEP_ITR();
            OIJSON_CHECK_ITR();
            switch (*itr) {
                case 'u':
                {
                    OIJSON_STEP_ITR();
                    unsigned char bytes[4] = { 0, 0, 0, 0 };
                    if (!escaped_unicode_to_bytes(&itr, size, bytes, 2)) {
                        return OIJSON_NULLCHAR;
                    }
                    if (*size >= 2 && bytes[2] >= 0xd8 && bytes[2] < 0xe0) {// check sequential escaped 'u'
                        if (itr[0] == '\\' && itr[1] == 'u') {
                            itr += 2;
                            (*size) -= 2;
                            bytes[0] = bytes[2];
                            bytes[1] = bytes[3];
                            if (!escaped_unicode_to_bytes(&itr, size, bytes, 2)) {
                                return OIJSON_NULLCHAR;
                            }
                        }
                    }
                    unsigned long codepoint;
                    if (!oijson_internal_utf16_to_codepoint(bytes, &codepoint) || (out_ptr && !oijson_internal_unicode_to_utf8(out_ptr, out_size_ptr, codepoint))) {
                        return OIJSON_NULLCHAR;
                    }
                    break;
                }
                default:
                    for (int i = 0; i < escape_table_len; i++) {
                        if (*itr == escape_table[i][0]) {
                            if (out_ptr && !oijson_internal_push_char(out_ptr, out_size_ptr, escape_table[i][1])) {
                                return OIJSON_NULLCHAR;
                            }
                            OIJSON_STEP_ITR();
                            return itr;
                        }
                    }
                    oijson_internal_error_set("invalid escaped control character");
                    return OIJSON_NULLCHAR;
            }
            break;
        default:
            for (unsigned int i = 0; i < byte_count; i++) {
                if (*(const unsigned char*)itr <= 0x1f) {
                    oijson_internal_error_set("unescaped control character");
                    return OIJSON_NULLCHAR;
                }
                if (out_ptr && !oijson_internal_push_char(out_ptr, out_size_ptr, *itr)) {
                    return OIJSON_NULLCHAR;
                }
                OIJSON_STEP_ITR();
            }
            break;
    }
    return itr;
}

static const char* oijson_internal_consume_string(const char* itr, unsigned int* size) {
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();

    if (*itr != '\"') {
        return OIJSON_NULLCHAR;
    }
    OIJSON_STEP_ITR();
    OIJSON_CHECK_ITR();
    while (*itr != '\"') {
        itr = oijson_internal_parse_char(itr, size, 0, 0);
        if (!itr) {
            return OIJSON_NULLCHAR;
        }
    }
    OIJSON_STEP_ITR();
    return itr;
}

static const char* oijson_internal_consume_number_info(const char* itr, unsigned int* size, const char** out_integer, unsigned int* out_integer_size, const char** out_fraction, unsigned int* out_fraction_size, const char** out_exponent, unsigned int* out_exponent_size) {
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();

    if (out_integer) {
        *out_integer = itr;
        if (out_integer_size) {
            *out_integer_size = *size;
        }
    }

    if (*itr == '-') {
        OIJSON_STEP_ITR();
        OIJSON_CHECK_ITR();
    }

    if (*itr == '0') {// straight to fraction
        OIJSON_STEP_ITR();
    }
    else {
        if (!(*size) || !oijson_internal_is_digit(*itr)) {
            return OIJSON_NULLCHAR;
        }
        OIJSON_STEP_ITR();
        while (*size && oijson_internal_is_digit(*itr)) {
            OIJSON_STEP_ITR();
        }
    }

    if (*itr == '.') {// fraction
        OIJSON_STEP_ITR();
        if (out_fraction) {
            *out_fraction = itr;
            if (out_fraction_size) {
                *out_fraction_size = *size;
            }
        }

        if (!(*size) || !oijson_internal_is_digit(*itr)) {
            return OIJSON_NULLCHAR;
        }
        OIJSON_STEP_ITR();
        while (*size && oijson_internal_is_digit(*itr)) {
            OIJSON_STEP_ITR();
        }
    }

    if (*size && (*itr == 'e' || *itr == 'E')) {
        OIJSON_STEP_ITR();
        OIJSON_CHECK_ITR();
        if (out_exponent) {
            *out_exponent = itr;
            if (out_exponent_size) {
                *out_exponent_size = *size;
            }
        }

        if (*itr == '-' || *itr == '+') {
            OIJSON_STEP_ITR();
            OIJSON_CHECK_ITR();
        }
        if (!oijson_internal_is_digit(*itr)) {
            return OIJSON_NULLCHAR;
        }
        OIJSON_STEP_ITR();
        while (*size && oijson_internal_is_digit(*itr)) {
            OIJSON_STEP_ITR();
        }
    }

    if (itr && oijson_internal_is_digit(*itr)) {
        oijson_internal_error_set("invalid number");
        return OIJSON_NULLCHAR;
    }

    return itr;
}

static const char* oijson_internal_consume_number(const char* itr, unsigned int* size) {
    return oijson_internal_consume_number_info(itr, size, 0, 0, 0, 0, 0, 0);
}

static const char* oijson_internal_consume_object(const char*, unsigned int*);
static const char* oijson_internal_consume_array(const char*, unsigned int*);

static const char* oijson_internal_consume_value(const char* itr, unsigned int* size) {
    const char*(*functions[])(const char*, unsigned int*) = {
        oijson_internal_consume_string,
        oijson_internal_consume_number,
        oijson_internal_consume_object,
        oijson_internal_consume_array,
        oijson_internal_consume_true,
        oijson_internal_consume_false,
        oijson_internal_consume_null,
    };
    int len = sizeof(functions) / sizeof(functions[0]);

    for (int i = 0; i < len; i++) {
        unsigned int temp_size = *size;
        const char* temp_itr = functions[i](itr, &temp_size);
        if (temp_itr) {
            *size = temp_size;
            return temp_itr;
        }
    }
    oijson_internal_error_set(*size ? "unexpected character" : "unexpected end of json string");
    return OIJSON_NULLCHAR;
}

static const char* oijson_internal_consume_name_value_pair(const char* itr, unsigned int* size, const char** name_start, unsigned int* name_size, const char** value_start, unsigned int* value_size) {
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();

    // read name
    if (name_start) {
        *name_start = itr;
    }
    if (name_size) {
        *name_size = *size;
    }
    itr = oijson_internal_consume_string(itr, size);
    if (!itr) {
        return OIJSON_NULLCHAR;
    }
    if (name_size) {
        *name_size -= *size;
    }

    itr = oijson_internal_consume_whitespace(itr, size);
    if (!itr) {
        return OIJSON_NULLCHAR;
    }
    if (*itr != ':') {
        oijson_internal_error_set("':' expected");
        return OIJSON_NULLCHAR;
    }

    OIJSON_STEP_ITR();// skip ':'
    if (value_start) {
        *value_start = itr;
    }
    if (value_size) {
        *value_size = *size;
    }
    itr = oijson_internal_consume_value(itr, size);
    if (value_size) {
        *value_size -= *size;
    }
    return itr;
}

static const char* oijson_internal_consume_object(const char* itr, unsigned int* size) {
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();
    if (*itr != '{') {
        return OIJSON_NULLCHAR;
    }

    OIJSON_STEP_ITR();// skip '{'
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();
    if (*itr == '}') {
        OIJSON_STEP_ITR();
        return itr;
    }

    while(1) {
        itr = oijson_internal_consume_name_value_pair(itr, size, 0, 0, 0, 0);
        if (!itr) {
            return OIJSON_NULLCHAR;
        }
        itr = oijson_internal_consume_whitespace(itr, size);
        OIJSON_CHECK_ITR();
        if (*itr == '}') {
            OIJSON_STEP_ITR();
            break;
        }
        if (*itr != ',') {
            oijson_internal_error_set("',' or '}' expected");
            return OIJSON_NULLCHAR;
        }
        OIJSON_STEP_ITR();// step over ','
    }
    return itr;
}

static const char* oijson_internal_consume_array(const char* itr, unsigned int* size) {
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();
    if (*itr != '[') {
        return OIJSON_NULLCHAR;
    }

    OIJSON_STEP_ITR();// step over ']'
    itr = oijson_internal_consume_whitespace(itr, size);
    OIJSON_CHECK_ITR();
    if (*itr == ']') {
        OIJSON_STEP_ITR();
        return itr;
    }

    while(1) {
        itr = oijson_internal_consume_value(itr, size);// value
        if (!itr) {
            return OIJSON_NULLCHAR;
        }
        itr = oijson_internal_consume_whitespace(itr, size);
        if (!itr) {
            return OIJSON_NULLCHAR;
        }
        OIJSON_CHECK_ITR();
        if (*itr == ']') {
            OIJSON_STEP_ITR();
            break;
        }
        if (*itr != ',') {
            oijson_internal_error_set("',' or ']' expected");
            return OIJSON_NULLCHAR;
        }
        OIJSON_STEP_ITR();// step over ','
    }
    return itr;
}

oijson oijson_parse(const char* string, unsigned int string_size) {
    string = oijson_internal_consume_whitespace(string, &string_size);
    if (!string) {
        oijson_internal_error_set("invalid string");
        return OIJSON_INVALID;
    }

    oijson out_json = OIJSON_INVALID;

    const char*(*consume_functions[])(const char*, unsigned int*) = {
        oijson_internal_consume_string,
        oijson_internal_consume_number,
        oijson_internal_consume_object,
        oijson_internal_consume_array,
        oijson_internal_consume_true,
        oijson_internal_consume_false,
        oijson_internal_consume_null,
    };
    oijson_type types[] = {
        oijson_type_string,
        oijson_type_number,
        oijson_type_object,
        oijson_type_array,
        oijson_type_true,
        oijson_type_false,
        oijson_type_null,
    };
    int len = sizeof(types) / sizeof(types[0]);

    for (int i = 0; i < len; i++) {
        unsigned int temp_size = string_size;
        const char* itr = consume_functions[i](string, &temp_size);
        if (itr) {
            unsigned int post_size = temp_size;// remainder after consumed object
            oijson_internal_consume_whitespace(itr, &post_size);

            if (post_size) {
                break;
            }
            out_json.buffer = string;
            out_json.size = string_size - temp_size;
            out_json.type = types[i];
            break;
        }
    }
    return out_json;
}


unsigned int oijson_object_count(oijson object) {
    if (object.type != oijson_type_object) {
        oijson_internal_error_set("not an object");
        return 0;
    }

    unsigned int count = 0;
    oijson_iterator iterator = oijson_iterator_create(object);
    while (iterator.type != oijson_iterator_type_invalid) {
        count++;
        oijson_iterator_advance(&iterator);
    }
    return count;
}

static int oijson_internal_check_value(const char* ptr, unsigned int len, const char* name) {
    ptr++;

    const char* key = ptr;
    unsigned int key_size = len - 2;

    unsigned int name_size = 0;
    {
        const char* itr = name;
        while (*itr) {
            itr++;
            name_size++;
        }
    }

    while (key_size && name_size) {
        char parsed_key[5] = { 0, 0, 0, 0, 0 };
        char* parsed_key_ptr = parsed_key;
        unsigned int parsed_key_size = 5;
        char parsed_name[5] = { 0, 0, 0, 0, 0 };
        char* parsed_name_ptr = parsed_name;
        unsigned int parsed_name_size = 5;

        key = oijson_internal_parse_char(key, &key_size, &parsed_key_ptr, &parsed_key_size);
        name = oijson_internal_parse_char(name, &name_size, &parsed_name_ptr, &parsed_name_size);

        if (!key && !name) {
            return 1;
        }
        if (parsed_key_size != parsed_name_size) {
            return 0;
        }
        for(int i = 0; i < 5; i++) {
            if (!parsed_key[i] || !parsed_name[i]) {
                break;
            }
            if (parsed_key[i] != parsed_name[i]) {
                return 0;
            }
        }
    }
    return !key_size && !name_size;
}

oijson oijson_object_value_by_name(oijson object, const char* name) {
    if (object.type != oijson_type_object || !name) {
        oijson_internal_error_set("not an object");
        return OIJSON_INVALID;
    }

    oijson_iterator iterator = oijson_iterator_create(object);
    while (iterator.type != oijson_iterator_type_invalid) {
        if (oijson_internal_check_value(iterator.name.buffer, iterator.name.size, name)) {
            return iterator.value;
        }
        oijson_iterator_advance(&iterator);
    }
    oijson_internal_error_set("name/value pair not found");
    return OIJSON_INVALID;
}

oijson oijson_object_value_by_index(oijson object, unsigned int index) {
    if (object.type != oijson_type_object) {
        oijson_internal_error_set("not an object");
        return OIJSON_INVALID;
    }

    oijson_iterator iterator = oijson_iterator_create(object);
    while (iterator.type != oijson_iterator_type_invalid && index--) {
        oijson_iterator_advance(&iterator);
    }
    if (iterator.type == oijson_iterator_type_invalid) {
        oijson_internal_error_set("index out of range");
    }
    return iterator.value;
}

oijson oijson_object_name_by_index(oijson object, unsigned int index) {
    if (object.type != oijson_type_object) {
        oijson_internal_error_set("not an object");
        return OIJSON_INVALID;
    }

    oijson_iterator iterator = oijson_iterator_create(object);
    while (iterator.type != oijson_iterator_type_invalid && index--) {
        oijson_iterator_advance(&iterator);
    }
    if (iterator.type == oijson_iterator_type_invalid) {
        oijson_internal_error_set("index out of range");
    }
    return iterator.name;
}


unsigned int oijson_array_count(oijson array) {
    if (array.type != oijson_type_array) {
        oijson_internal_error_set("not an array");
        return 0;
    }

    unsigned int count = 0;
    oijson_iterator iterator = oijson_iterator_create(array);
    while (iterator.type != oijson_iterator_type_invalid) {
        count++;
        oijson_iterator_advance(&iterator);
    }
    return count;
}

oijson oijson_array_value_by_index(oijson array, unsigned int index) {
    if (array.type != oijson_type_array) {
        oijson_internal_error_set("not an array");
        return OIJSON_INVALID;
    }

    oijson_iterator iterator = oijson_iterator_create(array);
    while (iterator.type != oijson_iterator_type_invalid && index--) {
        oijson_iterator_advance(&iterator);
    }
    if (iterator.type == oijson_iterator_type_invalid) {
        oijson_internal_error_set("index out of range");
    }
    return iterator.value;
}

static int oijson_internal_formatted_value(oijson value, char** out_ptr, unsigned int* out_size_ptr);

static int oijson_internal_formatted_object(oijson object, char** out_ptr, unsigned int* out_size_ptr) {
    if (!oijson_internal_push_char(out_ptr, out_size_ptr, '{')) {
        return 0;
    }

    oijson_iterator iterator = oijson_iterator_create(object);
    while (iterator.type != oijson_iterator_type_invalid) {
        if (!oijson_internal_formatted_value(iterator.name, out_ptr, out_size_ptr)) {
            return 0;
        }

        if (!oijson_internal_push_char(out_ptr, out_size_ptr, ':')) {
            return 0;
        }

        if (!oijson_internal_formatted_value(iterator.value, out_ptr, out_size_ptr)) {
            return 0;
        }

        oijson_iterator_advance(&iterator);
        if (iterator.type != oijson_iterator_type_invalid) {
            if (!oijson_internal_push_char(out_ptr, out_size_ptr, ',')) {
                return 0;
            }
        }
    }

    return oijson_internal_push_char(out_ptr, out_size_ptr, '}');
}

static int oijson_internal_formatted_array(oijson array, char** out_ptr, unsigned int* out_size_ptr) {
    if (!oijson_internal_push_char(out_ptr, out_size_ptr, '[')) {
        return 0;
    }

    oijson_iterator iterator = oijson_iterator_create(array);
    while (iterator.type != oijson_iterator_type_invalid) {
        if (!oijson_internal_formatted_value(iterator.value, out_ptr, out_size_ptr)) {
            return 0;
        }
        oijson_iterator_advance(&iterator);
        if (iterator.type != oijson_iterator_type_invalid) {
            if (!oijson_internal_push_char(out_ptr, out_size_ptr, ',')) {
                return 0;
            }
        }
    }

    return oijson_internal_push_char(out_ptr, out_size_ptr, ']');
}

static int oijson_internal_formatted_string(oijson value, char** out_ptr, unsigned int* out_size_ptr) {
    const char* itr = value.buffer;
    unsigned int size = value.size;
    do {
        itr = oijson_internal_parse_char(itr, &size, out_ptr, out_size_ptr);
        if (!itr) {
            return 0;
        }
    } while (*itr != '\"');
    return oijson_internal_push_char(out_ptr, out_size_ptr, '\"');
}

static int oijson_internal_formatted_value(oijson value, char** out_ptr, unsigned int* out_size_ptr) {
    switch (value.type) {
        case oijson_type_invalid:
            return 0;
        case oijson_type_object:
            if (!oijson_internal_formatted_object(value, out_ptr, out_size_ptr)) {
                return 0;
            }
            break;
        case oijson_type_array:
            if (!oijson_internal_formatted_array(value, out_ptr, out_size_ptr)) {
                return 0;
            }
            break;
        case oijson_type_string:
            return oijson_internal_formatted_string(value, out_ptr, out_size_ptr);
        default:
            for (unsigned int i = 0; i < value.size; i++) {
                if (!oijson_internal_push_char(out_ptr, out_size_ptr, value.buffer[i])) {
                    return 0;
                }
            }
            break;
    }
    return 1;
}

int oijson_value_formatted(oijson value, char* out, unsigned int out_size) {
    if (!oijson_internal_pre_truncate(&out, &out_size)) {
        return 0;
    }

    if (value.type == oijson_type_invalid) {
        oijson_internal_error_set("value is not valid");
        return 0;
    }

    if (!oijson_internal_formatted_value(value, &out, &out_size)) {
        return 0;
    }
    return out_size ? oijson_internal_push_char(&out, &out_size, '\0') : 1;
}

int oijson_value_as_string(oijson value, char* out, unsigned int out_size) {
    if (!oijson_internal_pre_truncate(&out, &out_size)) {
        return 0;
    }

    if (value.type != oijson_type_string) {
        oijson_internal_error_set("value is not a string");
        return 0;
    }

    const char* itr = value.buffer + 1;
    unsigned int size = value.size - 1;
    do {
        itr = oijson_internal_parse_char(itr, &size, &out, &out_size);
        if (!itr) {
            return 0;
        }
    } while (*itr != '\"');
    return out_size ? oijson_internal_push_char(&out, &out_size, '\0') : 1;
}

static const char* oijson_internal_parse_ull(const char* string, unsigned int string_size, unsigned long long* out) {
    string = oijson_internal_consume_whitespace(string, &string_size);
    if(!string || !string_size) {
        return OIJSON_NULLCHAR;
    }

    const char* ptr = string;
    const char* start = ptr;//due to previous checks, start is guaranteed to be a number here
    do {
        ptr++;
        string_size--;
    } while (string_size && ptr[0] >= '0' && ptr[0] <= '9');
    const char* end = ptr;

    if(out) {
        unsigned long long mul = 1;
        *out = 0;
        while(ptr != start) {
            ptr--;
            *out += mul * (unsigned long long)(*ptr - '0');
            mul *= 10;
        }
    }

    return end;
}

static const char* oijson_internal_parse_ll(const char* string, unsigned int string_size, long long* out) {
    string = oijson_internal_consume_whitespace(string, &string_size);
    if (!string || !string_size) {
        return OIJSON_NULLCHAR;
    }

    int negative = *string == '-';
    if (negative) {
        string++;
        string_size--;
    }
    unsigned long long ull;
    const char* ptr = oijson_internal_parse_ull(string, string_size, &ull);
    if(out) {
        *out = (long long)ull;
        if (negative) {
            *out = -(*out);
        }
    }
    return ptr;
}

int oijson_value_as_double(oijson value, double* out) {
    if (value.type != oijson_type_number) {
        oijson_internal_error_set("value is not a number");
        return 0;
    }

    long long integer = 0;
    unsigned long long fraction = 0;
    unsigned long long fraction_digits = 0;
    long long exponent = 0;

    unsigned int size = value.size;
    const char* integer_ptr = OIJSON_NULLCHAR;
    unsigned int integer_size;
    const char* fraction_ptr = OIJSON_NULLCHAR;
    unsigned int fraction_size;
    const char* exponent_ptr = OIJSON_NULLCHAR;
    unsigned int exponent_size;
    const char* ptr = oijson_internal_consume_number_info(value.buffer, &size, &integer_ptr, &integer_size, &fraction_ptr, &fraction_size, &exponent_ptr, &exponent_size);
    if(!ptr) {
        return 0;
    }

    if (out) {
        if (!oijson_internal_parse_ll(integer_ptr, integer_size, &integer)) {
            return 0;
        }
        *out = (double)integer;
        if (fraction_ptr) {
            if (!oijson_internal_parse_ull(fraction_ptr, fraction_size, &fraction)) {
                return 0;
            }
            const char* ptr2 = fraction_ptr;
            while (fraction_size && *ptr2 >= '0' && *ptr2 <= '9') {
                fraction_digits++;
                ptr2++;
            }

            double fraction_d = integer_ptr[0] == '-' ? -(double)fraction : (double)fraction;
            while (fraction_digits) {
                fraction_d /= 10.0;
                fraction_digits--;
            }
            *out += fraction_d;
        }
        if (exponent_ptr) {
            if (!oijson_internal_parse_ll(exponent_ptr, exponent_size, &exponent)) {
                return 0;
            }

            while (exponent > 0) {
                *out *= 10.0;
                exponent--;
            }
            while (exponent < 0) {
                *out /= 10.0;
                exponent++;
            }
        }
    }

    return 1;
}

int oijson_value_as_float(oijson value, float* out) {
    double d;
    if (oijson_value_as_double(value, &d)) {
        if (out) {
            *out = (float)d;
        }
        return 1;
    }
    return 0;
}

int oijson_value_as_long(oijson value, long* out) {
    if (value.type != oijson_type_number) {
        oijson_internal_error_set("value is not a number");
        return 0;
    }

    long long integer = 0;
    unsigned long long fraction = 0;
    unsigned long long fraction_digits = 0;
    long long exponent = 0;

    unsigned int size = value.size;
    const char* integer_ptr = OIJSON_NULLCHAR;
    unsigned int integer_size;
    const char* fraction_ptr = OIJSON_NULLCHAR;
    unsigned int fraction_size;
    const char* exponent_ptr = OIJSON_NULLCHAR;
    unsigned int exponent_size;
    const char* ptr = oijson_internal_consume_number_info(value.buffer, &size, &integer_ptr, &integer_size, &fraction_ptr, &fraction_size, &exponent_ptr, &exponent_size);
    if(!ptr) {
        return 0;
    }

    if (out) {
        if (!oijson_internal_parse_ll(integer_ptr, integer_size, &integer)) {
            return 0;
        }
        *out = (long)integer;
        if (fraction_ptr) {
            if (!oijson_internal_parse_ull(fraction_ptr, fraction_size, &fraction)) {
                return 0;
            }
            const char* ptr2 = fraction_ptr;
            while (fraction_size && *ptr2 >= '0' && *ptr2 <= '9') {
                fraction_digits++;
                ptr2++;
            }

            double fraction_d = integer_ptr[0] == '-' ? -(double)fraction : (double)fraction;
            while (fraction_digits) {
                fraction_d /= 10.0;
                fraction_digits--;
            }
            if (fraction_d < -0.5) {
                (*out)--;
            }
            else if (fraction_d > 0.5) {
                (*out)++;
            }
        }
        if (exponent_ptr) {
            if (!oijson_internal_parse_ll(exponent_ptr, exponent_size, &exponent)) {
                return 0;
            }

            while (exponent > 0) {
                *out *= 10;
                exponent--;
            }
            while (exponent < 0 && *out) {
                *out /= 10;
                exponent++;
            }
        }
    }

    return 1;
}

int oijson_value_as_int(oijson value, int* out) {
    long l;
    if (oijson_value_as_long(value, &l)) {
        if (out) {
            *out = (int)l;
        }
        return 1;
    }
    return 0;
}

static void oijson_internal_iterator_invalidate(oijson_iterator* iterator) {
    *iterator = (oijson_iterator) {
        .type = oijson_iterator_type_invalid,
        .name = OIJSON_INVALID,
        .value = OIJSON_INVALID,
        .ptr = OIJSON_NULLCHAR,
        .size = 0,
    };
}

static void oijson_internal_iterator_update(oijson_iterator* iterator) {
    switch (iterator->type) {
        case oijson_iterator_type_object:
            {
                const char* name_start;
                unsigned int name_size;
                const char* value_start;
                unsigned int value_size;
                unsigned int temp_size = iterator->size;

                const char* itr = oijson_internal_consume_name_value_pair(iterator->ptr, &temp_size, &name_start, &name_size, &value_start, &value_size);
                if (!itr) {
                    oijson_internal_iterator_invalidate(iterator);
                    return;
                }

                iterator->name = oijson_parse(name_start, name_size);
                iterator->value = oijson_parse(value_start, value_size);
            }
            break;
        case oijson_iterator_type_array:
            {
                const char* value_start = iterator->ptr;
                unsigned int value_size = iterator->size;
                const char* itr = oijson_internal_consume_value(iterator->ptr, &value_size);
                if (!itr) {
                    oijson_internal_iterator_invalidate(iterator);
                    return;
                }
                value_size = iterator->size - value_size;

                iterator->name = OIJSON_INVALID;
                iterator->value = oijson_parse(value_start, value_size);
            }
            break;
        default:
            oijson_internal_iterator_invalidate(iterator);
            break;
    }
}

oijson_iterator oijson_iterator_create(oijson value) {
    oijson_iterator iterator;
    oijson_internal_iterator_invalidate(&iterator);

    if (value.type == oijson_type_object) {
        iterator.type = oijson_iterator_type_object;
        iterator.size = value.size;
        iterator.ptr = oijson_internal_consume_whitespace(value.buffer, &iterator.size);
        iterator.ptr = oijson_internal_consume_utf8(value.buffer, &iterator.size);// skip '{'
    }
    else if (value.type == oijson_type_array) {
        iterator.type = oijson_iterator_type_array;
        iterator.size = value.size;
        iterator.ptr = oijson_internal_consume_whitespace(value.buffer, &iterator.size);
        iterator.ptr = oijson_internal_consume_utf8(value.buffer, &iterator.size);// skip '['
    }
    oijson_internal_iterator_update(&iterator);
    return iterator;
}

void oijson_iterator_advance(oijson_iterator* iterator) {
    switch (iterator->type) {
        case oijson_iterator_type_object:
            iterator->ptr = oijson_internal_consume_name_value_pair(iterator->ptr, &iterator->size, 0, 0, 0, 0);
            iterator->ptr = oijson_internal_consume_whitespace(iterator->ptr, &iterator->size);
            iterator->ptr = oijson_internal_consume_utf8(iterator->ptr, &iterator->size);// ','
            break;
        case oijson_iterator_type_array:
            iterator->ptr = oijson_internal_consume_value(iterator->ptr, &iterator->size);
            iterator->ptr = oijson_internal_consume_whitespace(iterator->ptr, &iterator->size);
            iterator->ptr = oijson_internal_consume_utf8(iterator->ptr, &iterator->size);// ','
            break;
        default:
            break;
    }
    oijson_internal_iterator_update(iterator);
}
