/* libxml2 owns the temporary tree. Only plain strings in the requested
 * Landmark arena escape. Never install a global loader or error handler. */
#include <lmk/values.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <string.h>

typedef struct {
    size_t count;
    lmk_String *fields;
} Events;

static lmk_String copy_text(const xmlChar *value) {
    if (!value || !*value) return (lmk_String){0};
    return lm_text((const char *)value, (size_t)xmlStrlen(value));
}

static bool emit(Events *events, const char *kind, const xmlChar *name,
                 const xmlNs *ns, const xmlChar *value) {
    if (events->count >= 100000) return false;
    if (events->fields) {
        lmk_String *row = events->fields + 4 * events->count;
        row[0] = lm_text(kind, strlen(kind));
        row[1] = copy_text(name);
        row[2] = copy_text(ns ? ns->href : NULL);
        row[3] = copy_text(value);
    }
    events->count++;
    return true;
}

/* Traverse iteratively on the small task stack. Count first to impose an
 * event budget before reserving the result, then copy the same tree. */
static bool walk(xmlNode *root, Events *out) {
    xmlNode *node = root;
    for (;;) {
        if (node->type == XML_ELEMENT_NODE) {
            if (!emit(out, "start", node->name, node->ns, NULL)) return false;
            for (xmlAttr *attr = node->properties; attr; attr = attr->next) {
                xmlChar *value = out->fields
                    ? xmlNodeListGetString(node->doc, attr->children, 1) : NULL;
                bool ok = emit(out, "attribute", attr->name, attr->ns, value);
                xmlFree(value);
                if (!ok) return false;
            }
            if (node->children) {
                node = node->children;
                continue;
            }
        } else if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
            if (!emit(out, "text", NULL, NULL, node->content)) return false;
        } else if (node->type == XML_ENTITY_REF_NODE) {
            return false;
        }
        for (;;) {
            if (node->type == XML_ELEMENT_NODE &&
                !emit(out, "end", node->name, node->ns, NULL)) return false;
            if (node == root) return true;
            if (node->next) {
                node = node->next;
                break;
            }
            node = node->parent;
        }
    }
}

/* Stop at the DTD declaration, before processing its internal subset.
 * This parser context is private to this call. Other readers keep their
 * own entity loaders and SAX handlers. */
static void reject_dtd(void *context, const xmlChar *name,
                       const xmlChar *external, const xmlChar *system) {
    (void)name;
    (void)external;
    (void)system;
    xmlStopParser((xmlParserCtxtPtr)context);
}

lmk_Array lm_parse_markup(lmk_String input, bool html) {
    const char *data = (const char *)input.data;
    xmlDoc *doc = NULL;
    if (input.length && input.length <= 1048576 && !memchr(data, 0, input.length)) {
        // Never enable DTD loading, entity substitution, XInclude or HUGE.
        // Force UTF-8 even if an input declaration claims a different charset.
        int flags = XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
                    XML_PARSE_IGNORE_ENC;
        if (html) {
            doc = htmlReadMemory(data, (int)input.length, NULL, "UTF-8",
                                 flags | HTML_PARSE_NODEFDTD);
        } else {
            xmlParserCtxtPtr parser = xmlNewParserCtxt();
            if (parser) {
                parser->sax->internalSubset = reject_dtd;
#if LIBXML_VERSION >= 21300
                flags |= XML_PARSE_NO_XXE;
#endif
                doc = xmlCtxtReadMemory(parser, data, (int)input.length,
                                        NULL, "UTF-8", flags);
                xmlFreeParserCtxt(parser);
            }
        }
    }
    xmlNode *root = doc ? xmlDocGetRootElement(doc) : NULL;
    Events events = {0};
    if (!root || (!html && (doc->intSubset || doc->extSubset)) || !walk(root, &events)) {
        if (doc) xmlFreeDoc(doc);
        const char *message = "Invalid or unsupported markup";
        lm_raise(lm_text(message, strlen(message)), (lmk_String){0}, lm_text("EMARKUP", 7));
        return (lmk_Array){0};
    }
    lmk_Array result = lm_array(NULL, events.count * 4, sizeof(lmk_String));
    events = (Events){.fields = result.data};
    bool ok = walk(root, &events);
    xmlFreeDoc(doc);
    if (!ok || events.count != result.length / 4) lm_fail("Markup event count changed");
    return result;
}
