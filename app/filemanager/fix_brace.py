m = open('main.c').read()
old = '                rc = fo_mkdirs(dst) == FO_OK && gz_to_file(src, out) == 0 ? FO_OK : FO_ERR_ZIP;\n            else if (sl > 3 && !strcasecmp(src + sl - 3, ".7z"))'
assert m.count(old) == 1, m.count(old)
m = m.replace(old, '                rc = fo_mkdirs(dst) == FO_OK && gz_to_file(src, out) == 0 ? FO_OK : FO_ERR_ZIP;\n            }\n            else if (sl > 3 && !strcasecmp(src + sl - 3, ".7z"))')
open('main.c', 'w').write(m)
print('closing brace added')
