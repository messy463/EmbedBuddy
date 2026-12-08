"""Use saved real source projects to verify hardware docs. Never calls a model."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

driver=Path(sys.argv[1]).resolve()
matrix=json.loads(Path('output/repair_reliability_review/final_matrix.json').read_text(encoding='utf-8-sig'))
expected={
    'buzzer':{'PB8'},'buzzer_pwm':{'PA8'},
    'dht_uart':{'PB12','PC13','PA9','PA10'},
    'mpu_uart':{'PB6','PB7','PA9','PA10'},
    'adc_uart':{'PA0','PC13','PA9','PA10'},
    'motor_uart':{'PA6','PA7','PB12','PB13','PB14','PB15','PB0','PA9','PA10'},
}
out=Path('output/hardware_review/cases');out.mkdir(parents=True,exist_ok=True)
results=[]
for case in matrix['cases']:
    project=Path(case['keil']['hex']).parents[2]
    sources=[{'name':p.relative_to(project).as_posix(),'content':p.read_text(encoding='utf-8-sig')}
             for p in (project/'Core').rglob('*') if p.suffix in ('.c','.h')]
    devices=[name for name in ('mpu6050','tb6612') if name in case['request'].lower()]
    spec={'required_devices':devices,'original_request':case['request']}
    request={'mcu':'STM32F103C8T6','assigns':[],'spec':spec,'codefiles':sources}
    result=subprocess.run([str(driver)],input=json.dumps(request),text=True,encoding='utf-8',
                          capture_output=True,timeout=30,env=dict(os.environ,MINIBUDDY_NO_LLM='1'))
    assert result.returncode==0,(case['name'],result.stderr)
    docs=json.loads(result.stdout)
    assert docs['ok'],docs.get('error')
    files={f['name']:f['content'] for f in docs['files']}
    assert {'wiring.md','wiring.svg','circuit.svg','hardware_connections.json'}<=files.keys()
    actual={a['pin'] for a in docs['data']['assigns'] if re.fullmatch(r'P[A-G]\d+',a['pin'])}
    assert actual==expected[case['name']],(case['name'],actual,expected[case['name']])
    target=out/case['name'];target.mkdir(exist_ok=True)
    for name,content in files.items():
        (target/name).write_text(content,encoding='utf-8')
    for name in ('wiring.svg','circuit.svg'):
        node=ET.fromstring(files[name]);assert node.tag.endswith('svg')
        for pin in actual:assert pin in files[name],(case['name'],name,pin)
        assert len(files[name])>1000
    for pin in actual:assert pin in files['wiring.md']
    if case['name']=='motor_uart':
        for label in ('PWMA','PWMB','AIN1','AIN2','BIN1','BIN2','STBY','VM_EXT','MOTOR_A1','MOTOR_B2'):
            assert label in files['circuit.svg'] and label in files['wiring.svg'],label
    results.append({'case':case['name'],'pins':sorted(actual),'connections':len(docs['data']['assigns']),
                    'warnings':docs['data']['warnings'],'xml_valid':True,'passed':True})
    print('PASS',case['name'],','.join(sorted(actual)),flush=True)
(out/'results.json').write_text(json.dumps({'model_calls':0,'cases':results},ensure_ascii=False,indent=2),encoding='utf-8')
print('PASS six real source projects: all final GPIO pins, both valid SVGs and exported connection table')
