#include <cassert>
#include "yyjson.h"

int main() {
    const char* json = "{\"product\":\"KaiUpdater\",\"ok\":true}";
    yyjson_doc* doc = yyjson_read(json, 34, 0);
    assert(doc != nullptr);
    yyjson_val* root = yyjson_doc_get_root(doc);
    assert(yyjson_is_obj(root));
    yyjson_val* ok = yyjson_obj_get(root, "ok");
    assert(yyjson_is_true(ok));
    yyjson_doc_free(doc);
    return 0;
}
