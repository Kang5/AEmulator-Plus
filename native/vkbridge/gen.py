#!/usr/bin/env python3
"""The Vulkan bridge's generated halves: python3 gen.py <path to vk.xml>

Reads the Khronos registry and, for the commands listed in COMMANDS below, writes
  g_ops.h    opcodes, the kinds of handle, a hash of the command list (guest and host refuse each other when it differs)
  g_codec.h  enc_<struct>() / dec_<struct>() for every structure those commands reach (shared by both sides)
  g_guest.h  gen_<command>(): the guest driver's entry points, which put the call into the stream
  g_host.h   the decoder: h_<command>() plays one call on the phone's Vulkan and answers

The stream is described in wire.h. What the generator does not do (and what the sides write by hand in guest.c / host.c):
  * pNext chains: not sent (a non-null pNext is reported and dropped), except VkSamplerYcbcrConversionInfo on a sampler and an image view
    (PNEXT_YCBCR: one u64, the conversion's id, 0 for none); the guest is shown Vulkan 1.1 (1.0 below Android 9) without extensions
  * VkAllocationCallbacks: never sent, the host passes NULL
  * commands in CUSTOM_GUEST (memory mapping, the instance/device creation which filter extensions, the proc-address queries)
  * guest.c also answers three core commands itself, without the host: vkGetPipelineCacheData (no data), vkGetImageSparseMemoryRequirements and
    vkQueueBindSparse (no sparse resources). Android's loader needs every Vulkan 1.0 device command of the driver, or vkCreateDevice fails.
Adding a command to COMMANDS is all it takes for one the generator can express (plain handles, structures, arrays with a length).
"""
import hashlib
import re
import sys
import xml.etree.ElementTree as ET

COMMANDS = '''
vkCreateInstance vkDestroyInstance vkEnumeratePhysicalDevices
vkGetPhysicalDeviceProperties vkGetPhysicalDeviceFeatures vkGetPhysicalDeviceFormatProperties
vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceQueueFamilyProperties
vkCreateDevice vkDestroyDevice vkGetDeviceQueue
vkQueueSubmit vkQueueWaitIdle vkDeviceWaitIdle
vkAllocateMemory vkFreeMemory
vkCreateFence vkDestroyFence vkResetFences vkGetFenceStatus vkWaitForFences
vkCreateSemaphore vkDestroySemaphore
vkCreateBuffer vkDestroyBuffer vkGetBufferMemoryRequirements vkBindBufferMemory vkCreateBufferView vkDestroyBufferView
vkCreateImage vkDestroyImage vkGetImageMemoryRequirements vkBindImageMemory vkGetImageSubresourceLayout
vkCreateImageView vkDestroyImageView vkCreateSampler vkDestroySampler
vkCreateSamplerYcbcrConversion vkDestroySamplerYcbcrConversion
vkCreateShaderModule vkDestroyShaderModule vkCreatePipelineCache vkDestroyPipelineCache
vkCreateGraphicsPipelines vkCreateComputePipelines vkDestroyPipeline
vkCreatePipelineLayout vkDestroyPipelineLayout vkCreateDescriptorSetLayout vkDestroyDescriptorSetLayout
vkCreateDescriptorPool vkDestroyDescriptorPool vkResetDescriptorPool vkAllocateDescriptorSets vkFreeDescriptorSets
vkUpdateDescriptorSets vkCreateRenderPass vkDestroyRenderPass vkCreateFramebuffer vkDestroyFramebuffer
vkCreateCommandPool vkDestroyCommandPool vkResetCommandPool vkAllocateCommandBuffers vkFreeCommandBuffers
vkBeginCommandBuffer vkEndCommandBuffer vkResetCommandBuffer
vkCmdBindPipeline vkCmdSetViewport vkCmdSetScissor vkCmdSetLineWidth vkCmdSetDepthBias vkCmdSetBlendConstants
vkCmdSetDepthBounds vkCmdSetStencilCompareMask vkCmdSetStencilWriteMask vkCmdSetStencilReference
vkCmdBindDescriptorSets vkCmdBindIndexBuffer vkCmdBindVertexBuffers vkCmdDraw vkCmdDrawIndexed vkCmdDrawIndirect
vkCmdDrawIndexedIndirect vkCmdDispatch vkCmdDispatchIndirect vkCmdCopyBuffer vkCmdCopyImage vkCmdBlitImage
vkCmdCopyBufferToImage vkCmdCopyImageToBuffer vkCmdUpdateBuffer vkCmdFillBuffer vkCmdClearColorImage
vkCmdClearDepthStencilImage vkCmdClearAttachments vkCmdResolveImage vkCmdPipelineBarrier vkCmdPushConstants
vkCmdBeginRenderPass vkCmdNextSubpass vkCmdEndRenderPass vkCmdExecuteCommands
vkCreateEvent vkDestroyEvent vkGetEventStatus vkSetEvent vkResetEvent
vkCmdSetEvent vkCmdResetEvent vkCmdWaitEvents
vkCreateQueryPool vkDestroyQueryPool vkGetQueryPoolResults
vkCmdBeginQuery vkCmdEndQuery vkCmdResetQueryPool vkCmdWriteTimestamp vkCmdCopyQueryPoolResults
vkGetDeviceMemoryCommitment vkGetRenderAreaGranularity vkMergePipelineCaches
'''.split()

# Entry points the guest answers with a function of its own (guest.c: it filters what is sent, or answers itself); the
# generated gen_<name> is still there for it to call.
CUSTOM_GUEST = {'vkCreateInstance', 'vkCreateDevice', 'vkGetPhysicalDeviceProperties', 'vkGetPhysicalDeviceFeatures',
                'vkGetPhysicalDeviceQueueFamilyProperties', 'vkCreateImage', 'vkDestroyImage', 'vkAllocateMemory',
                'vkCmdPipelineBarrier', 'vkBindImageMemory'}
# run on the guest before / after the generated call (guest.c defines vkb_pre_<name> / vkb_post_<name>)
PRE = {'vkQueueSubmit', 'vkFreeMemory'}
POST = {'vkGetPhysicalDeviceFormatProperties', 'vkQueueSubmit', 'vkQueueWaitIdle', 'vkDeviceWaitIdle', 'vkWaitForFences', 'vkGetFenceStatus', 'vkAllocateMemory', 'vkFreeCommandBuffers',
        'vkGetPhysicalDeviceMemoryProperties', 'vkDestroyDevice', 'vkDestroyCommandPool', 'vkDestroyInstance'}
# the object a new handle belongs to, when it is not the command's first parameter
PARENT = {'vkAllocateCommandBuffers': ('pAllocateInfo->commandPool', 'VkCommandPool'),
          'vkAllocateDescriptorSets': ('pAllocateInfo->descriptorPool', 'VkDescriptorPool')}
# the host runs vkh_post_<name>(conn, parameters..., result) after the call and its answer (host.c)
HOST_POST = {'vkAllocateMemory', 'vkCreateImage', 'vkBindImageMemory', 'vkGetDeviceQueue'}
# the host runs vkh_pre_<n>(conn, parameters...) before the call (host.c)
# the structures whose pNext may carry a VkSamplerYcbcrConversionInfo (the only chained structure the stream has)
PNEXT_YCBCR = {'VkSamplerCreateInfo', 'VkImageViewCreateInfo'}
HOST_PRE = {'vkDestroyDevice', 'vkCreateInstance', 'vkCreateDevice'}
# the host runs vkh_fix_<n>(conn, parameters...) after the real call and before the answer is written, so it can change what the guest is told (host.c)
HOST_FIX = {'vkGetPhysicalDeviceProperties'}
# vkDestroy* of these takes every object that belongs to them along
OWNERS = {'vkDestroyInstance', 'vkDestroyDevice', 'vkDestroyCommandPool', 'vkDestroyDescriptorPool', 'vkResetDescriptorPool'}
# (vkResetCommandPool is not an owner reset: it only resets the pool's command buffers, they stay allocated and the guest keeps using their handles -
#  forgetting them made every later vkBeginCommandBuffer fail with VK_ERROR_INITIALIZATION_FAILED, which is hwui over Skia's Vulkan: nothing drew)
# structures the generator does not walk: written by hand below
OVERRIDE = {'VkWriteDescriptorSet'}
# unions go over as their bytes (none of them holds a pointer)
UNION_BYTES = {'VkClearColorValue': 16, 'VkClearValue': 16}

PRIM = {'uint8_t': 4, 'int8_t': 4, 'uint16_t': 4, 'int16_t': 4, 'uint32_t': 4, 'int32_t': 4, 'float': 4, 'char': 4,
        'uint64_t': 8, 'int64_t': 8, 'size_t': 8, 'double': 8}

root = ET.parse(sys.argv[1]).getroot()


def flat(el):
    """the text of an element without its comments"""
    out = [el.text or '']
    for c in el:
        if c.tag != 'comment':
            out.append(flat(c))
        out.append(c.tail or '')
    return ''.join(out)


def vulkan_api(el):
    api = el.get('api')
    return api is None or 'vulkan' in api.split(',')


consts = {}
for e in root.iter('enums'):
    if e.get('name') == 'API Constants':
        for en in e.findall('enum'):
            v = en.get('value')
            if v is not None and re.fullmatch(r'\d+', v):
                consts[en.get('name')] = int(v)
enums64 = {e.get('name') for e in root.iter('enums') if e.get('bitwidth') == '64'}

types = {}
for t in root.find('types').findall('type'):
    if not vulkan_api(t):
        continue
    cat = t.get('category')
    nm = t.get('name') or (t.find('name').text if t.find('name') is not None else None)
    if not nm:
        continue
    d = {'cat': cat, 'el': t, 'alias': t.get('alias')}
    if cat == 'basetype' and t.find('type') is not None:
        d['under'] = t.find('type').text
    if cat == 'bitmask' and t.find('type') is not None:
        d['under'] = t.find('type').text
    if cat == 'handle':
        d['disp'] = 'VK_DEFINE_HANDLE' in flat(t) and 'NON_DISPATCHABLE' not in flat(t)
    types[nm] = d


def canon(nm):
    while nm in types and types[nm].get('alias'):
        nm = types[nm]['alias']
    return nm


def classify(ty):
    """('prim', 4|8, ctype) | ('handle', disp) | ('struct',) | ('union',) | ('void',)"""
    ty = canon(ty)
    if ty == 'void':
        return ('void',)
    if ty in PRIM:
        return ('prim', PRIM[ty])
    t = types.get(ty)
    if not t:
        raise SystemExit('unknown type ' + ty)
    c = t['cat']
    if c == 'basetype' or c == 'bitmask':
        u = t.get('under')
        if not u:
            raise SystemExit('type without a base: ' + ty)
        r = classify(u)
        return r
    if c == 'enum':
        return ('prim', 8 if ty in enums64 else 4)
    if c == 'handle':
        return ('handle', t['disp'])
    if c == 'struct':
        return ('struct',)
    if c == 'union':
        return ('union',)
    raise SystemExit('cannot send %s (%s)' % (ty, c))


def parse_field(el):
    """a struct member or a command parameter"""
    ty_el, nm_el = el.find('type'), el.find('name')
    pre = el.text or ''
    between = ty_el.tail or ''
    f = {'type': ty_el.text, 'name': nm_el.text, 'ptr': between.count('*'), 'const': 'const' in pre,
         'text': ' '.join(flat(el).split()), 'optional': el.get('optional'), 'values': el.get('values'),
         'lens': None, 'dims': []}
    ln = el.get('len')
    if ln:
        alt = el.get('altlen')
        parts = ln.split(',')
        if 'latexmath' in parts[0]:
            parts[0] = alt
        f['lens'] = parts
    tail = (nm_el.tail or '')
    if '[' in tail or el.find('enum') is not None:
        en = el.find('enum')
        if en is not None:
            f['dims'].append(consts[en.text])
        else:
            f['dims'].append(int(re.search(r'\[(\d+)\]', tail).group(1)))
    if ':' in tail:
        raise SystemExit('bit field ' + f['name'])
    return f


def struct_members(name):
    t = types[canon(name)]
    return [parse_field(m) for m in t['el'].findall('member') if vulkan_api(m)]


cmds = {}
for c in root.find('commands').findall('command'):
    if c.get('alias') or not vulkan_api(c):
        continue
    proto = c.find('proto')
    nm = proto.find('name').text
    ret = proto.find('type').text
    params = [parse_field(p) for p in c.findall('param') if vulkan_api(p)]
    cmds[nm] = {'name': nm, 'ret': ret, 'params': params}
missing = [n for n in COMMANDS if n not in cmds]
if missing:
    raise SystemExit('not in the registry: %s' % missing)

ident = re.compile(r'(?<![\w.>])([A-Za-z_]\w*)(?!\w)')


def cexpr(expr, scope):
    """a length expression of the registry in terms of C variables: scope maps a name to its expression"""
    def sub(m):
        n = m.group(1)
        rest = expr[m.end():]
        if rest.startswith('->') or rest.startswith('.'):
            return scope.get(n, n) if n in scope and scope[n] == n else n
        return scope.get(n, n)
    return ident.sub(sub, expr)


# ------------------------------------------------------------------------------------------------------------------
# elements
# ------------------------------------------------------------------------------------------------------------------
KIND = {}


def kind_of(ty):
    ty = canon(ty)
    KIND.setdefault(ty, len(KIND) + 1)
    return 'K_' + ty[2:]


def enc_elem(ty, L, depth=0):
    c = classify(ty)
    if c[0] == 'prim':
        if canon(ty) == 'float':
            return 'wr_f32(w, %s);' % L
        if canon(ty) == 'double':
            return 'wr_f64(w, %s);' % L
        return ('wr_u32(w, (uint32_t)(%s));' if c[1] == 4 else 'wr_u64(w, (uint64_t)(%s));') % L
    if c[0] == 'handle':
        return 'wr_u64(w, %s(%s));' % ('VKB_ENC_D' if c[1] else 'VKB_ENC_N', L)
    if c[0] == 'struct':
        if canon(ty) in OVERRIDE or True:
            return 'enc_%s(w, &(%s));' % (canon(ty), L)
    if c[0] == 'union':
        return 'wr_bytes(w, &(%s), %d);' % (L, UNION_BYTES[canon(ty)])
    raise SystemExit('enc ' + ty)


def dec_elem(ty, L):
    c = classify(ty)
    if c[0] == 'prim':
        if canon(ty) == 'float':
            return '%s = rd_f32(r);' % L
        if canon(ty) == 'double':
            return '%s = rd_f64(r);' % L
        return ('%s = (__typeof__(%s))rd_u32(r);' if c[1] == 4 else '%s = (__typeof__(%s))rd_u64(r);') % (L, L)
    if c[0] == 'handle':
        return '%s = %s(r, %s, __typeof__(%s), rd_u64(r));' % (L, 'VKB_DEC_D' if c[1] else 'VKB_DEC_N', kind_of(ty), L)
    if c[0] == 'struct':
        return 'dec_%s(r, &(%s));' % (canon(ty), L)
    if c[0] == 'union':
        return 'rd_bytes(r, &(%s), %d);' % (L, UNION_BYTES[canon(ty)])
    raise SystemExit('dec ' + ty)


def bulk_size(ty):
    """arrays of these go over as one block (both ends are little-endian: the same bytes as unit by unit)"""
    c = classify(ty)
    return c[1] if c[0] == 'prim' else 0


def enc_field(f, L, scope, depth=0):
    """statements that put the field (an lvalue L) into w"""
    ty = f['type']
    if f['dims']:
        n = f['dims'][0]
        if canon(ty) in ('char', 'uint8_t'):
            return 'wr_bytes(w, %s, %d);' % (L, n)
        v = 'i%d' % depth
        return 'for (uint32_t %s = 0; %s < %d; %s++) { %s }' % (v, v, n, v, enc_elem(ty, '%s[%s]' % (L, v)))
    if f['ptr'] == 0:
        return enc_elem(ty, L)
    lens = f['lens'] or []
    v = 'i%d' % depth
    if f['ptr'] == 1:
        if lens and lens[0] == 'null-terminated':
            return 'wr_u32(w, %s != 0); if (%s) wr_str(w, %s);' % (L, L, L)
        if lens:
            n = '(uint32_t)(%s)' % cexpr(lens[0], scope)
            if classify(ty)[0] == 'void':
                body = 'wr_bytes(w, %s, n_);' % L
            elif bulk_size(ty) and canon(ty) not in ('char',):
                body = 'wr_bytes(w, %s, (size_t)n_ * %d);' % (L, bulk_size(ty))
            else:
                body = 'for (uint32_t %s = 0; %s < n_; %s++) { %s }' % (v, v, v, enc_elem(ty, '%s[%s]' % (L, v)))
            return 'wr_u32(w, %s != 0); if (%s) { uint32_t n_ = %s; wr_u32(w, n_); %s }' % (L, L, n, body)
        return 'wr_u32(w, %s != 0); if (%s) { %s }' % (L, L, enc_elem(ty, '(*%s)' % L))
    if f['ptr'] == 2 and canon(ty) == 'char' and len(lens) == 2 and lens[1] == 'null-terminated':
        n = '(uint32_t)(%s)' % cexpr(lens[0], scope)
        return ('wr_u32(w, %s != 0); if (%s) { uint32_t n_ = %s; wr_u32(w, n_); '
                'for (uint32_t %s = 0; %s < n_; %s++) wr_str(w, %s[%s]); }') % (L, L, n, v, v, v, L, v)
    raise SystemExit('cannot encode %s' % f['text'])


def needs_nonnull(f):
    """a handle the registry does not allow to be VK_NULL_HANDLE: the guest sending 0 for it would hand the driver a null it
    dereferences (the host is the application's process: a broken or hostile guest must not be able to take it down this way)"""
    return (classify(f['type'])[0] == 'handle' and f['ptr'] == 0 and not f['dims']
            and (f['optional'] or '').split(',')[0] != 'true')


def dec_field(f, L, scope, nvar, checks, depth=0):
    """statements that read the field into the lvalue L (arrays come from the arena); the element count is checked against
    the length the structure itself gives, once everything is read (checks)"""
    ty = f['type']
    if f['dims']:
        n = f['dims'][0]
        if canon(ty) in ('char', 'uint8_t'):
            return 'rd_bytes(r, %s, %d);' % (L, n)
        v = 'i%d' % depth
        return 'for (uint32_t %s = 0; %s < %d; %s++) { %s }' % (v, v, n, v, dec_elem(ty, '%s[%s]' % (L, v)))
    if f['ptr'] == 0:
        return dec_elem(ty, L) + (' if (!%s) r->err = 1;' % L if needs_nonnull(f) else '')
    lens = f['lens'] or []
    v = 'i%d' % depth
    ct = ty
    if f['ptr'] == 1:
        if lens and lens[0] == 'null-terminated':
            return 'if (rd_u32(r)) %s = rd_str(r);' % L
        if lens:
            if classify(ty)[0] == 'void':
                alloc, body = 'uint8_t *a_ = (uint8_t *)rd_alloc(r, n_);', 'if (a_) rd_bytes(r, a_, n_);'
            else:
                alloc = '%s *a_ = (%s *)rd_alloc(r, (size_t)n_ * sizeof(%s));' % (ct, ct, ct)
                if bulk_size(ty) and canon(ty) not in ('char',):
                    body = 'if (a_) rd_bytes(r, a_, (size_t)n_ * %d);' % bulk_size(ty)
                else:
                    body = 'if (a_) for (uint32_t %s = 0; %s < n_; %s++) { %s }' % (v, v, v, dec_elem(ty, 'a_[%s]' % v))
            checks.append('if (%s && (uint64_t)(%s) > %s) r->err = 1;' % (L, cexpr(lens[0], scope), nvar))
            if (f['optional'] or '').split(',')[0] != 'true':
                # (an array that must be there when it has elements: no pointer and a count would have the driver read from NULL)
                checks.append('if (!%s && (uint64_t)(%s)) r->err = 1;' % (L, cexpr(lens[0], scope)))
            return 'if (rd_u32(r)) { uint32_t n_ = rd_count(r); %s %s = n_; %s %s = a_; }' % (alloc, nvar, body, L)
        if (f['optional'] or '').split(',')[0] != 'true' and classify(ty)[0] == 'struct':
            checks.append('if (!%s) r->err = 1;' % L)                       # (a structure the call needs: no pointer, no call)
        return ('if (rd_u32(r)) { %s *a_ = (%s *)rd_alloc(r, sizeof(%s)); if (a_) { %s } %s = a_; }'
                % (ct, ct, ct, dec_elem(ty, '(*a_)'), L))
    if f['ptr'] == 2 and canon(ty) == 'char' and len(lens) == 2 and lens[1] == 'null-terminated':
        checks.append('if (%s && (uint64_t)(%s) > %s) r->err = 1;' % (L, cexpr(lens[0], scope), nvar))
        checks.append('if (!%s && (uint64_t)(%s)) r->err = 1;' % (L, cexpr(lens[0], scope)))        # (names: never a count without them)
        return ('if (rd_u32(r)) { uint32_t n_ = rd_count(r); char **a_ = (char **)rd_alloc(r, (size_t)n_ * sizeof(char *)); %s = n_; '
                'for (uint32_t %s = 0; a_ && %s < n_; %s++) a_[%s] = rd_str(r); %s = (__typeof__(%s))a_; }'
                % (nvar, v, v, v, v, L, L))
    raise SystemExit('cannot decode %s' % f['text'])


# ------------------------------------------------------------------------------------------------------------------
# structures
# ------------------------------------------------------------------------------------------------------------------
OVERRIDE_CODE = {
    'VkWriteDescriptorSet': (
        '''    wr_u64(w, VKB_ENC_N(s->dstSet)); wr_u32(w, s->dstBinding); wr_u32(w, s->dstArrayElement);
    wr_u32(w, s->descriptorCount); wr_u32(w, (uint32_t)s->descriptorType);
    if (s->pNext) vkb_pnext_dropped("VkWriteDescriptorSet");
    /* only the array of the descriptor's type is meant (the others may hold anything) */
    switch (s->descriptorType) {
    case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        for (uint32_t i = 0; i < s->descriptorCount; i++) {
            wr_u64(w, VKB_ENC_N(s->pImageInfo[i].sampler)); wr_u64(w, VKB_ENC_N(s->pImageInfo[i].imageView));
            wr_u32(w, (uint32_t)s->pImageInfo[i].imageLayout);
        }
        break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
        for (uint32_t i = 0; i < s->descriptorCount; i++) {
            wr_u64(w, VKB_ENC_N(s->pBufferInfo[i].buffer)); wr_u64(w, (uint64_t)s->pBufferInfo[i].offset);
            wr_u64(w, (uint64_t)s->pBufferInfo[i].range);
        }
        break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        for (uint32_t i = 0; i < s->descriptorCount; i++) wr_u64(w, VKB_ENC_N(s->pTexelBufferView[i]));
        break;
    default: break;
    }
''',
        '''    s->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    s->dstSet = VKB_DEC_N(r, K_DescriptorSet, VkDescriptorSet, rd_u64(r)); s->dstBinding = rd_u32(r);
    s->dstArrayElement = rd_u32(r); s->descriptorCount = rd_count(r); s->descriptorType = (VkDescriptorType)rd_u32(r);
    switch (s->descriptorType) {
    case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: {
        VkDescriptorImageInfo *a = (VkDescriptorImageInfo *)rd_alloc(r, (size_t)s->descriptorCount * sizeof(*a));
        for (uint32_t i = 0; a && i < s->descriptorCount; i++) {
            a[i].sampler = VKB_DEC_N(r, K_Sampler, VkSampler, rd_u64(r)); a[i].imageView = VKB_DEC_N(r, K_ImageView, VkImageView, rd_u64(r));
            a[i].imageLayout = (VkImageLayout)rd_u32(r);
        }
        s->pImageInfo = a; break; }
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: {
        VkDescriptorBufferInfo *a = (VkDescriptorBufferInfo *)rd_alloc(r, (size_t)s->descriptorCount * sizeof(*a));
        for (uint32_t i = 0; a && i < s->descriptorCount; i++) {
            a[i].buffer = VKB_DEC_N(r, K_Buffer, VkBuffer, rd_u64(r)); a[i].offset = rd_u64(r); a[i].range = rd_u64(r);
        }
        s->pBufferInfo = a; break; }
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {
        VkBufferView *a = (VkBufferView *)rd_alloc(r, (size_t)s->descriptorCount * sizeof(*a));
        for (uint32_t i = 0; a && i < s->descriptorCount; i++) a[i] = VKB_DEC_N(r, K_BufferView, VkBufferView, rd_u64(r));
        s->pTexelBufferView = a; break; }
    default: r->err = 1; break;
    }
'''),
}
for _k in ('Sampler', 'ImageView', 'DescriptorSet', 'Buffer', 'BufferView'):
    kind_of('Vk' + _k)

struct_order = []


def walk_struct(name):
    name = canon(name)
    if name in struct_order:
        return
    if name in OVERRIDE:
        struct_order.append(name)
        return
    for m in struct_members(name):
        if m['name'] in ('sType', 'pNext'):
            continue
        c = classify(m['type'])
        if c[0] == 'struct':
            walk_struct(m['type'])
        elif c[0] == 'handle':
            kind_of(m['type'])
    struct_order.append(name)


for n in COMMANDS:
    for p in cmds[n]['params']:
        if p['name'] == 'pAllocator':
            continue
        c = classify(p['type'])
        if c[0] == 'struct':
            walk_struct(p['type'])
        elif c[0] == 'handle':
            kind_of(p['type'])


def struct_codec(name):
    if name in OVERRIDE_CODE:
        e, d = OVERRIDE_CODE[name]
        return ('static void enc_%s(Wr *w, const %s *s) {\n%s}\n' % (name, name, e),
                'static void dec_%s(Rd *r, %s *s) {\n%s}\n' % (name, name, d))
    members = [m for m in struct_members(name)]
    scope = {m['name']: 's->' + m['name'] for m in members}
    enc, dec, checks, decls = [], [], [], []
    for m in members:
        if m['name'] == 'sType':
            if m['values']:
                dec.append('    s->sType = %s;' % m['values'])
            continue
        if m['name'] == 'pNext':
            if name in PNEXT_YCBCR:
                kind_of('VkSamplerYcbcrConversion')
                enc.append('''    { uint64_t y = 0;
      for (const VkBaseInStructure *c = (const VkBaseInStructure *)s->pNext; c; c = c->pNext) {
          if (c->sType == VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO) y = VKB_ENC_N(((const VkSamplerYcbcrConversionInfo *)c)->conversion);
          else vkb_pnext_dropped("%s");
      }
      wr_u64(w, y); }''' % name)
                dec.append('''    { uint64_t y = rd_u64(r);
      s->pNext = 0;
      if (y) {
          VkSamplerYcbcrConversionInfo *yi = (VkSamplerYcbcrConversionInfo *)rd_alloc(r, sizeof *yi);
          if (yi) {
              memset(yi, 0, sizeof *yi);
              yi->sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO;
              yi->conversion = VKB_DEC_N(r, K_SamplerYcbcrConversion, VkSamplerYcbcrConversion, y);
              s->pNext = yi;
          }
      } }''')
                continue
            enc.append('    if (s->pNext) vkb_pnext_dropped("%s");' % name)
            continue
        L = 's->' + m['name']
        nvar = 'n_' + m['name']
        enc.append('    ' + enc_field(m, L, scope))
        before = len(checks)
        d = dec_field(m, L, scope, nvar, checks)
        if len(checks) > before:
            decls.append('    uint32_t %s = 0;' % nvar)
        dec.append('    ' + d)
    e = 'static void enc_%s(Wr *w, const %s *s) {\n%s\n}\n' % (name, name, '\n'.join(enc))
    d = 'static void dec_%s(Rd *r, %s *s) {\n%s\n%s\n%s\n}\n' % (
        name, name, '\n'.join(decls), '\n'.join(dec), '\n'.join('    ' + c for c in checks))
    return e, d


# ------------------------------------------------------------------------------------------------------------------
# commands
# ------------------------------------------------------------------------------------------------------------------
def analyse(cmd):
    """what each parameter is on the wire: 'skip', 'in', 'out' (one value), 'outarr' (an array the host fills), and for a count
    that is read and written ('inout')"""
    names = {p['name'] for p in cmd['params']}
    counted = set()
    for p in cmd['params']:
        if p['lens'] and p['lens'][0] in names:
            counted.add(p['lens'][0])
        elif p['lens']:
            m = re.match(r'^\w+', p['lens'][0])
    for p in cmd['params']:
        n = p['name']
        if n == 'pAllocator':
            p['role'] = 'skip'
        elif p['ptr'] == 0 or (p['const'] and p['ptr'] >= 1):
            p['role'] = 'in'
        elif p['ptr'] == 1:
            if p['lens'] and p['lens'][0] != 'null-terminated':
                p['role'] = 'outarr'
            elif n in counted:
                p['role'] = 'inout'
            else:
                p['role'] = 'out'
        else:
            raise SystemExit('parameter %s of %s' % (p['text'], cmd['name']))
    return counted


def param_decl(p):
    return p['text']


def param_scope(cmd):
    sc = {}
    for p in cmd['params']:
        if p['role'] in ('inout',):
            sc[p['name']] = '(*%s)' % p['name']
        else:
            sc[p['name']] = p['name']
    return sc


def guest_cmd(cmd):
    name, ret = cmd['name'], cmd['ret']
    cmd['counted'] = analyse(cmd)
    sc = param_scope(cmd)
    ps = [p for p in cmd['params'] if p['role'] != 'skip']
    has_res = ret == 'VkResult'
    sync = has_res or any(p['role'] in ('out', 'outarr', 'inout') for p in ps)
    cmd['sync'], cmd['has_res'] = sync, has_res
    args = ', '.join(p['name'] for p in cmd['params'])
    decl = ', '.join(param_decl(p) for p in cmd['params']) or 'void'
    L = []
    L.append('static VKAPI_ATTR %s VKAPI_CALL gen_%s(%s) {' % (ret, name, decl))
    if has_res:
        L.append('    VkResult res_ = VK_ERROR_DEVICE_LOST;')
    if name in PRE:
        L.append('    vkb_pre_%s(%s);' % (name, args))
    L.append('    Wr *w = vkb_begin(VKB_OP_%s, %d);' % (name, 1 if sync else 0))
    L.append('    if (!w) return%s;' % (' res_' if has_res else ''))
    for p in ps:
        n = p['name']
        if p['role'] == 'in':
            L.append('    ' + enc_field(p, n, sc))
        elif p['role'] == 'out':
            L.append('    int has_%s = %s != 0; wr_u32(w, has_%s);' % (n, n, n))
        elif p['role'] == 'inout':
            L.append('    int has_%s = %s != 0; wr_u32(w, has_%s); if (has_%s) { %s }' % (n, n, n, n, enc_elem(p['type'], '(*%s)' % n)))
        elif p['role'] == 'outarr':
            L.append('    int has_%s = %s != 0; wr_u32(w, has_%s);' % (n, n, n))
            L.append('    uint32_t cap_%s = has_%s ? (uint32_t)(%s) : 0;' % (n, n, cexpr(p['lens'][0], sc)))
    if sync:
        L.append('    Rd *r = vkb_call();')
        L.append('    if (!r) return%s;' % (' res_' if has_res else ''))
        if has_res:
            L.append('    res_ = (VkResult)rd_u32(r);')
        for p in ps:
            n = p['name']
            c = classify(p['type'])
            if name in PARENT:
                pexpr = '%s(%s)' % ('VKB_ENC_D' if classify(PARENT[name][1])[1] else 'VKB_ENC_N', PARENT[name][0])
            elif classify(cmd['params'][0]['type'])[0] == 'handle':
                pexpr = '%s(%s)' % ('VKB_ENC_D' if classify(cmd['params'][0]['type'])[1] else 'VKB_ENC_N', cmd['params'][0]['name'])
            else:
                pexpr = '0'
            if p['role'] == 'out':
                if c[0] == 'handle':
                    L.append('    if (has_%s) { uint64_t id_ = rd_u64(r); *%s = %s; }' % (n, n, out_handle(c, p['type'], 'id_', pexpr)))
                else:
                    L.append('    if (has_%s) { %s }' % (n, dec_elem(p['type'], '(*%s)' % n)))
            elif p['role'] == 'inout':
                L.append('    if (has_%s) { %s }' % (n, dec_elem(p['type'], '(*%s)' % n)))
            elif p['role'] == 'outarr':
                if c[0] == 'handle':
                    inner = 'uint64_t id_ = rd_u64(r); %s[i_] = %s;' % (n, out_handle(c, p['type'], 'id_', pexpr))
                elif c[0] == 'void':
                    inner = None
                elif bulk_size(p['type']):
                    inner = None
                else:
                    inner = dec_elem(p['type'], '%s[i_]' % n)
                L.append('    { uint32_t n_ = rd_u32(r); if (n_ > cap_%s) { r->err = 1; n_ = 0; }' % n)
                if c[0] == 'void':
                    L.append('      rd_bytes(r, %s, n_);' % n)
                elif bulk_size(p['type']):
                    L.append('      rd_bytes(r, %s, (size_t)n_ * %d);' % (n, bulk_size(p['type'])))
                else:
                    L.append('      for (uint32_t i_ = 0; i_ < n_; i_++) { %s }' % inner)
                L.append('    }')
        L.append('    if (r->err) { vkb_broken();%s }' % (' res_ = VK_ERROR_DEVICE_LOST;' if has_res else ''))
        L.append('    vkb_done(r);')
    else:
        L.append('    vkb_queued();')
    if name in POST:
        L.append('    vkb_post_%s(%s%s);' % (name, args, ', res_' if has_res else ''))
    if has_res:
        L.append('    return res_;')
    L.append('}')
    return '\n'.join(L) + '\n'


def out_handle(c, ty, idv, pexpr):
    k = kind_of(ty)
    return ('VKB_OUT_D(%s, %s, %s, %s)' % (ty, k, idv, pexpr)) if c[1] else ('VKB_OUT_N(%s, %s)' % (ty, idv))


def host_cmd(cmd):
    name, ret = cmd['name'], cmd['ret']
    sc = param_scope(cmd)
    ps = [p for p in cmd['params'] if p['role'] != 'skip']
    has_res, sync = cmd['has_res'], cmd['sync']
    L = ['static void h_%s(Conn *c, Rd *r, Wr *w) {' % name]
    L.append('    (void)c; (void)w;')
    checks = []
    for p in ps:
        n, c_ = p['name'], classify(p['type'])
        t = p['type']
        if p['role'] == 'in':
            decl = p['text']
            # a variable of the parameter's own type: strip a "const" that only qualifies the pointee
            if p['ptr'] == 0 and not p['dims']:
                L.append('    %s %s; memset(&%s, 0, sizeof(%s));' % (t, n, n, n))
            elif p['dims']:
                L.append('    %s %s[%d]; memset(%s, 0, sizeof(%s));' % (t, n, p['dims'][0], n, n))
            elif p['ptr'] == 2:
                L.append('    const char *const *%s = 0;' % n)
            elif c_[0] == 'void':
                L.append('    const void *%s = 0;' % n)
            else:
                L.append('    const %s *%s = 0;' % (t, n))
            nvar = 'n_' + n
            if p['ptr'] and p['lens']:
                L.append('    uint32_t %s = 0;' % nvar)
            if p['ptr'] and not p['lens']:
                pass
            if p['dims']:
                L.append('    ' + dec_field(p, n, sc, nvar, checks))
            elif p['ptr'] == 0:
                L.append('    ' + dec_elem(t, n))
                if needs_nonnull(p):
                    checks.append('if (!%s) r->err = 1;' % n)
            else:
                L.append('    ' + dec_field(p, n, sc, nvar, checks))
        elif p['role'] == 'out':
            L.append('    int has_%s = (int)rd_u32(r); %s st_%s; memset(&st_%s, 0, sizeof(st_%s)); %s *%s = has_%s ? &st_%s : 0;'
                     % (n, t, n, n, n, t, n, n, n))
        elif p['role'] == 'inout':
            L.append('    int has_%s = (int)rd_u32(r); %s st_%s; memset(&st_%s, 0, sizeof(st_%s)); if (has_%s) { %s }'
                     % (n, t, n, n, n, n, dec_elem(t, 'st_' + n)))
            L.append('    %s *%s = has_%s ? &st_%s : 0;' % (t, n, n, n))
        elif p['role'] == 'outarr':
            L.append('    int has_%s = (int)rd_u32(r);' % n)
            elem = 'uint8_t' if c_[0] == 'void' else t
            # (an array sized by a count the guest passes through a pointer: when it sends the array but no count, there is no size)
            # (the length is compared as the 64-bit number the guest sent: truncated to 32 bits first, a size of 2^32 + 8 would give a buffer of 8
            # bytes and the driver, which is told the whole size, would write past it)
            cnt = [q for q in ps if q['name'] == p['lens'][0] and q['role'] == 'inout']
            if cnt:
                L.append('    if (has_%s && !%s) r->err = 1;' % (n, cnt[0]['name']))
                L.append('    uint64_t cap64_%s = (has_%s && %s) ? (uint64_t)(%s) : 0;' % (n, n, cnt[0]['name'], cexpr(p['lens'][0], sc)))
            else:
                lenx = cexpr(p['lens'][0], sc)
                base = re.match(r'^(\w+)->', lenx)           # (a count inside a structure the guest may not have sent)
                L.append('    uint64_t cap64_%s = (has_%s%s) ? (uint64_t)(%s) : 0;' % (n, n, ' && ' + base.group(1) if base else '', lenx))
            L.append('    if (cap64_%s > VKB_MAX_COUNT) r->err = 1;' % n)
            L.append('    uint32_t cap_%s = r->err ? 0 : (uint32_t)cap64_%s;' % (n, n))
            L.append('    %s *%s = (has_%s && !r->err) ? (%s *)rd_alloc(r, (size_t)(cap_%s ? cap_%s : 1) * sizeof(%s)) : 0;'
                     % ('void' if c_[0] == 'void' else t, n, n, 'void' if c_[0] == 'void' else t, n, n, elem))
    for p in ps:
        # (an output the registry does not allow to be NULL: the driver would write through the null the guest asked for)
        if p['role'] in ('out', 'inout', 'outarr') and (p['optional'] or '').split(',')[0] != 'true':
            checks.append('if (!has_%s) r->err = 1;' % p['name'])
    for ck in checks:
        L.append('    ' + ck)
    L.append('    if (r->err) {%s return; }' % (' wr_u32(w, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);' if has_res else ''))
    # the real call
    call_args = ', '.join(('NULL' if p['name'] == 'pAllocator' else p['name']) for p in cmd['params'])
    pre = []
    destroy_id = None
    dobj = cmd['params'][0] if name in ('vkDestroyInstance', 'vkDestroyDevice') else cmd['params'][1] if len(cmd['params']) > 1 else None
    # (vkFreeMemory ends a handle like a destroy does: left in the table, the id would reach the driver a second time - a double
    # free from a guest that frees twice - and MEM_WRITE / MEM_READ would use a mapping that is gone)
    if (name.startswith('vkDestroy') or name == 'vkFreeMemory') and dobj and dobj['role'] == 'in' and classify(dobj['type'])[0] == 'handle':
        destroy_id = dobj['name']
        if name in OWNERS:
            L.append('    uint64_t did_ = vkh_id_of(c, %s, (uint64_t)(uintptr_t)%s);' % (kind_of(dobj['type']), destroy_id))
    call = 'p_%s(%s)' % (name, call_args)
    first = cmd['params'][0]
    if name in HOST_PRE:
        L.append('    vkh_pre_%s(c, %s);' % (name, ', '.join(p['name'] for p in ps)))
    if has_res:
        L.append('    VkResult res_ = %s;' % call)
    else:
        L.append('    %s;' % call)
    if name in HOST_FIX:
        L.append('    vkh_fix_%s(c, %s);' % (name, ', '.join(p['name'] for p in ps)))
    if name in ('vkFreeCommandBuffers', 'vkFreeDescriptorSets'):
        arr = [p for p in cmd['params'] if p['lens'] and p['role'] == 'in'][0]
        L.append('    for (uint32_t i_ = 0; i_ < %s; i_++) vkh_remove(c, %s, (uint64_t)(uintptr_t)%s[i_]);'
                 % (cexpr(arr['lens'][0], sc), kind_of(arr['type']), arr['name']))
    if destroy_id:
        L.append('    vkh_remove(c, %s, (uint64_t)(uintptr_t)%s);' % (kind_of(dobj['type']), destroy_id))
    if name in OWNERS and destroy_id:
        L.append('    vkh_remove_children(c, did_);')
    if name in OWNERS and not destroy_id:
        # (a reset: the pool stays, what it handed out is gone)
        L.append('    vkh_remove_children(c, vkh_id_of(c, %s, (uint64_t)(uintptr_t)%s));' % (kind_of(cmd['params'][1]['type']), cmd['params'][1]['name']))
    if sync:
        if has_res:
            L.append('    wr_u32(w, (uint32_t)res_);')
        for p in ps:
            n, c_, t = p['name'], classify(p['type']), p['type']
            if name in PARENT:
                pexpr = 'vkh_id_of(c, %s, (uint64_t)(uintptr_t)(%s))' % (kind_of(PARENT[name][1]), PARENT[name][0])
            elif classify(first['type'])[0] == 'handle':
                pexpr = 'vkh_id_of(c, %s, (uint64_t)(uintptr_t)(%s))' % (kind_of(first['type']), first['name'])
            else:
                pexpr = '0'
            if p['role'] == 'out':
                if c_[0] == 'handle':
                    L.append('    if (has_%s) wr_u64(w, VKB_ADD(c, %s, (uint64_t)(uintptr_t)st_%s, %s));' % (n, kind_of(t), n, pexpr))
                else:
                    L.append('    if (has_%s) { %s }' % (n, enc_elem(t, 'st_' + n)))
            elif p['role'] == 'inout':
                L.append('    if (has_%s) { %s }' % (n, enc_elem(t, 'st_' + n)))
            elif p['role'] == 'outarr':
                L.append('    { uint32_t n_ = %s ? (uint32_t)(%s) : 0; if (n_ > cap_%s) n_ = cap_%s; wr_u32(w, n_);'
                         % (n, cexpr(p['lens'][0], sc), n, n))
                if c_[0] == 'handle':
                    L.append('      for (uint32_t i_ = 0; i_ < n_; i_++) wr_u64(w, VKB_ADD(c, %s, (uint64_t)(uintptr_t)%s[i_], %s));'
                             % (kind_of(t), n, pexpr))
                elif c_[0] == 'void':
                    L.append('      wr_bytes(w, %s, n_);' % n)
                elif bulk_size(t):
                    L.append('      wr_bytes(w, %s, (size_t)n_ * %d);' % (n, bulk_size(t)))
                else:
                    L.append('      for (uint32_t i_ = 0; i_ < n_; i_++) { %s }' % enc_elem(t, '%s[i_]' % n))
                L.append('    }')
    if name in HOST_POST:
        L.append('    vkh_post_%s(c, %s%s);' % (name, ', '.join(p['name'] for p in ps), ', res_' if has_res else ''))
    L.append('}')
    return '\n'.join(L) + '\n'


# ------------------------------------------------------------------------------------------------------------------
# write
# ------------------------------------------------------------------------------------------------------------------
HDR = '/* GENERATED by gen.py from vk.xml (Vulkan-Headers %s): do not edit */\n'
ver = re.search(r'VK_HEADER_VERSION</name>\s*(\d+)', open(sys.argv[1]).read())
HDR = HDR % ('1.4.%s' % ver.group(1) if ver else '?')

for n in COMMANDS:
    analyse(cmds[n])
    cmds[n]['counted'] = None
guest_src = {n: guest_cmd(cmds[n]) for n in COMMANDS}      # (also decides kinds and sync)
host_src = {n: host_cmd(cmds[n]) for n in COMMANDS}

sig = hashlib.sha1()
for n in COMMANDS:
    sig.update(('%s(%s)' % (n, ','.join(p['text'] for p in cmds[n]['params']))).encode())
for s in struct_order:
    sig.update(s.encode())
    if s not in OVERRIDE:
        for m in struct_members(s):
            sig.update(m['text'].encode())
h = int(sig.hexdigest()[:8], 16)

with open('g_ops.h', 'w') as f:
    f.write(HDR)
    f.write('#define VKB_COMMAND_HASH 0x%08xu\n#define VKB_COMMAND_COUNT %d\n' % (h, len(COMMANDS)))
    f.write('enum {\n' + ''.join('    VKB_OP_%s = VKB_OP_FIRST_CMD + %d,\n' % (n, i) for i, n in enumerate(COMMANDS)) + '};\n')
    f.write('/* the kinds of handle the host numbers */\nenum {\n    K_NONE = 0,\n' + ''.join(
        '    %s = %d,\n' % ('K_' + k[2:], v) for k, v in sorted(KIND.items(), key=lambda kv: kv[1])) +
        '    K_COUNT\n};\n')
    f.write('static const char *const vkb_kind_name[K_COUNT] = { "?",\n' + ''.join(
        '    "%s",\n' % k for k, v in sorted(KIND.items(), key=lambda kv: kv[1])) + '};\n')
    f.write('static const char *const vkb_op_name[VKB_COMMAND_COUNT] = {\n' + ''.join('    "%s",\n' % n for n in COMMANDS) + '};\n')

with open('g_codec.h', 'w') as f:
    f.write(HDR)
    f.write('/* needs: Wr/Rd (wire.h), VKB_ENC_D/N, VKB_DEC_D/N, vkb_pnext_dropped (guest.c / host.c define them) */\n')
    codecs = [struct_codec(s) for s in struct_order]
    f.write('\n'.join('static void enc_%s(Wr *w, const %s *s);\nstatic void dec_%s(Rd *r, %s *s);' % (s, s, s, s) for s in struct_order) + '\n\n')
    for e, d in codecs:
        f.write(e + d + '\n')

with open('g_guest.h', 'w') as f:
    f.write(HDR)
    f.write('/* needs: vkb_begin / vkb_call / vkb_done / vkb_queued / vkb_broken, VKB_ENC_D/N, VKB_OUT_D/N, vkb_pre_*, vkb_post_* */\n')
    for n in COMMANDS:
        f.write(guest_src[n] + '\n')
    f.write('#define VKB_GEN_TABLE(X) \\\n' + ' \\\n'.join('    X(%s)' % n for n in COMMANDS if n not in CUSTOM_GUEST) + '\n')

with open('g_host.h', 'w') as f:
    f.write(HDR)
    f.write('/* needs: Conn, vkh_id_of / vkh_remove / vkh_remove_children, VKB_ADD, vkh_log, vkh_post_* */\n')
    f.write('/* the phone\'s own entry points */\n')
    for n in COMMANDS:
        f.write('static PFN_%s p_%s;\n' % (n, n))
    f.write('static int vkh_load(void *(*get)(const char *)) {\n    int missing = 0;\n')
    for n in COMMANDS:
        f.write('    if (!(p_%s = (PFN_%s)get("%s"))) { missing++; vkh_log("missing %s"); }\n' % (n, n, n, n))
    f.write('    return missing;\n}\n\n')
    for n in COMMANDS:
        f.write(host_src[n] + '\n')
    f.write('/* one call: 0 when the opcode is not a Vulkan command; the answer (if the command has one) is in w */\n')
    f.write('static int vkh_dispatch(Conn *c, uint32_t op, Rd *r, Wr *w, int *answers) {\n    switch (op) {\n')
    for n in COMMANDS:
        f.write('    case VKB_OP_%s: *answers = %d; h_%s(c, r, w); return 1;\n' % (n, 1 if cmds[n]['sync'] else 0, n))
    f.write('    default: return 0;\n    }\n}\n')

# Every Vulkan 1.0 device-level command (what Android's loader asks of a driver when it makes a device: one missing and vkCreateDevice fails),
# for tests/e2e.c. Written only when the tests directory is there (the registry is the source: the list is not typed in).
import os
if os.path.isdir('tests'):
    feats = [f for f in root.findall('feature') if f.get('name') in ('VK_VERSION_1_0', 'VK_BASE_VERSION_1_0', 'VK_COMPUTE_VERSION_1_0', 'VK_GRAPHICS_VERSION_1_0')]
    first_type = {}
    for c in root.find('commands').findall('command'):
        if not c.get('alias'):
            first_type[c.find('proto').find('name').text] = c.find('param').find('type').text
    core_dev = []
    for f in feats:
        for rq in f.findall('require'):
            for e in rq.findall('command'):
                if first_type.get(e.get('name')) in ('VkDevice', 'VkQueue', 'VkCommandBuffer') and e.get('name') not in core_dev:
                    core_dev.append(e.get('name'))
    with open('tests/core10_device.inc', 'w') as f:
        f.write(HDR)
        f.write('/* the %d Vulkan 1.0 device-level commands (the first parameter is a VkDevice, VkQueue or VkCommandBuffer) */\n' % len(core_dev))
        f.write(',\n'.join('    "%s"' % n for n in core_dev) + ',\n')

print('commands %d, structures %d, kinds %d, hash %08x' % (len(COMMANDS), len(struct_order), len(KIND), h))
