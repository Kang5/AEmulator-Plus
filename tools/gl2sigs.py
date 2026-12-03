import re,json
def parse(path):
    out={}
    src=open(path).read()
    for m in re.finditer(r'GL_APICALL\s+(.+?)\s*GL_APIENTRY\s+(\w+)\s*\((.*?)\);',src,re.S):
        ret,name,args=m.group(1).strip(),m.group(2),' '.join(m.group(3).split())
        ps=[]
        if args!='void':
            for a in args.split(','):
                mm=re.match(r'(.*?)(\w+)$',a.strip()); ps.append((mm.group(1).strip(),mm.group(2)))
        out[name]=(ret,ps)
    return out
def load():
    d={}
    for h in ('GLES2/gl2.h','GLES2/gl2ext.h'): d.update(parse('/usr/include/'+h))
    return d
