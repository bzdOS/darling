#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: gen-vulkan-bridge.py
# PURPOSE: list from vk.xml what of Vulkan would let a driver of the host call code of the guest.
# INTENT: the guest's driver gives the host driver's functions to the guest as they are; threads of the host driver have
#         no guest thread data, so an extension with a callback is not shown. The list is the registry's, not a hand's.
# DEPENDENCIES: python3, vk.xml.
# PUBLIC_API: python3 gen-vulkan-bridge.py VK_XML > vk_bridge_gen.h
# END_AI_HEADER
import sys
import xml.etree.ElementTree as ET


def name_of(node):
    return node.get('name') or node.findtext('name') or node.findtext('proto/name')


def for_vulkan(node, key):
    return 'vulkan' in (node.get(key) or 'vulkan').split(',')


root = ET.parse(sys.argv[1]).getroot()
types = [t for t in root.findall('types/type') if for_vulkan(t, 'api')]
callbacks = {name_of(t) for t in types if t.get('category') == 'funcpointer'} - {'PFN_vkVoidFunction'}
if not callbacks:
    sys.exit('gen-vulkan-bridge: no function pointer types in the registry, its schema changed')
members = {name_of(t): {m.findtext('type') for m in t.findall('member')}
           for t in types if t.get('category') in ('struct', 'union')}

# allocation callbacks are a parameter of core commands: the driver refuses them instead of hiding anything
ALLOCATOR = 'VkAllocationCallbacks'
carriers = callbacks - members[ALLOCATOR]
grown = True
while grown:
    grown = False
    for struct, held in members.items():
        if struct != ALLOCATOR and struct not in carriers and held & carriers:
            carriers.add(struct)
            grown = True

commands, aliases = {}, {}
for c in root.findall('commands/command'):
    if not for_vulkan(c, 'api'):
        continue
    if c.get('alias'):
        aliases[c.get('name')] = c.get('alias')
    else:
        commands[c.findtext('proto/name')] = {p.findtext('type') for p in c.findall('param')} | {c.findtext('proto/type')}
for alias, target in aliases.items():
    commands[alias] = commands.get(target, set())


def required(node, tag):
    return {r.get('name') for block in node.findall('require') if for_vulkan(block, 'api') for r in block.findall(tag)}


hidden, extensions = {}, []
kept = set()
for feature in root.findall('feature'):
    if for_vulkan(feature, 'api'):
        kept |= required(feature, 'command')
for ext in root.findall('extensions/extension'):
    if not for_vulkan(ext, 'supported'):
        continue
    own = required(ext, 'command')
    if required(ext, 'type') & carriers or any(commands.get(c, set()) & carriers for c in own):
        extensions.append(ext.get('name'))
        hidden[ext.get('name')] = own
    else:
        kept |= own
dropped = sorted(set().union(*hidden.values()) - kept) if hidden else []
if not extensions or not dropped:
    sys.exit('gen-vulkan-bridge: nothing to hide found, the registry schema changed')


def table(name, items):
    return 'static const char* const %s[] = {\n%s};\n' % (name, ''.join('\t"%s",\n' % i for i in items))


print('/* Made by gen-vulkan-bridge.py from vk.xml, do not edit. */')
print(table('vkb_hidden_extensions', sorted(extensions)), end='')
print(table('vkb_hidden_commands', dropped), end='')
print('gen-vulkan-bridge: %d callback types, %d extensions and %d commands hidden' %
      (len(callbacks), len(extensions), len(dropped)), file=sys.stderr)
