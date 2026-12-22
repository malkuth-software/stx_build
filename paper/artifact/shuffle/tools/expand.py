import re
from pathlib import Path
text=Path('before.mir').read_text()
def replace(source,old,new):
 if source.count(old)!=1:raise ValueError(old)
 return source.replace(old,new)
if 'LDRWui' in text:
 for i in (17,21):
  print(next(x for x in text.splitlines() if f'id: {i},' in x))
 text=replace(text,'    %18:gpr32 = MADDWrrr %10, %14, %8','    %17:gpr32 = MADDWrrr %10, %14, $wzr\n    %18:gpr32 = ADDWrr %17, %8')
 text=replace(text,'    %22:gpr32 = SUBWrr %18, %15\n    %23:gpr32 = MADDWrrr %20, %11, %22',
              '    %21:gpr32 = MADDWrrr %20, %11, $wzr\n    %22:gpr32 = SUBWrr %18, %15\n    %23:gpr32 = ADDWrr %21, %22')
else:
 source,= [x for x in text.splitlines() if ' = IMUL32rm ' in x]
 info=source.split(' :: ')[1]
 assert '%ir.1,' in info
 assert not re.search(r'%11\b',text.split('body:')[-1])
 old='    %14:gr32 = SUB32rr %14, %16, implicit-def dead $eflags'
 text=replace(text,old,'    %11:gr32 = MOV32rm %6, 1, $noreg, 0, $noreg :: '+info+'\n'+old)
 text=replace(text,source,'    %23:gr32 = IMUL32rr %23, %11, implicit-def dead $eflags')
Path('fixed.mir').write_text(text)
