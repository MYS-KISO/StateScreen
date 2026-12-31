"""PC-only forecast and seven-day spending study. Synthetic sample data."""
import preview_standalone as ui
from math import isqrt

fonts = ui.load_fonts(ui.FONT_PATH)


def disk(s, x, y, radius, color):
    for dy in range(-radius, radius + 1):
        dx = isqrt(radius**2 - dy**2)
        s.line(x-dx, x+dx, y+dy, 1, color)

B, K, G = ui.BLUE, ui.BLACK, ui.GREEN


def trend(s, top, values):
    # Uniform daily intervals, independent zero-based scales in yuan.
    limit = max(values) * 1.1
    bottom = top + 80
    points = [(228 + 35*i, bottom-round(64*v/limit)) for i,v in enumerate(values)]
    s.line(219, 447, bottom, 1, K)
    for (x, y), (a, b) in zip(points, points[1:]):
        n = max(a-x, abs(b-y))
        for i in range(n+1):
            px = round(x+(a-x)*i/n)
            py = round(y+(b-y)*i/n)
            s.fill(px-1, py-1, px+1, py+1, B)
    for i,(x,y) in enumerate(points):
        disk(s,x,y,4,B)
        s.text(x,bottom+6,17,K,1,['26','27','28','29','30','31','01'][i])
    s.text(218,top-25,17,K,0,'12月>1月')
    s.text(452,top-25,17,B,2,f'近7日共 ¥{sum(values):.2f}')


def preview(multiple=False, mode='normal', balances=(83.28, 165.70), output=None):
    s = ui.Scene(fonts)
    s.text(20, 8, 34, K, 0, '1月2日 周六')
    s.text(386, 8, 17, K, 2, '刷新 09:30')
    s.outline(392, 12, 415, 23, K)
    s.fill(416, 15, 417, 20, K)
    s.fill(394, 14, 410, 21, K)
    s.text(460, 8, 17, K, 2, '87%')
    s.text(460, 28, 17, K, 2, 'IP 192.168.1.111')
    s.line(16, 464, 52, 2, K)
    s.text(22, 64, 38, B, 0, '多云 12℃')
    s.text(24, 114, 17, K, 0, '最高 15℃ / 最低 6℃')
    if multiple:
        for i,(label,bg,fg) in enumerate([
            ('暴雨',ui.RED,ui.WHITE),('雷电',None,K),
            ('大风',ui.YELLOW,K),('寒潮',B,ui.WHITE)]):
            x,y = 250+(i%2)*107, 59+(i//2)*31
            if bg is None:
                s.round_dither_fill(x,y,x+98,y+26,ui.RED,ui.YELLOW,6)
            else:
                s.round_fill(x,y,x+98,y+26,bg,6)
            s.text(x+49,y+2,17,fg,1,'▲ '+label,halo=ui.WHITE if bg is None else None)
        s.text(456,119,17,B,2,'3小时后小雨')
    else:
        s.round_fill(276, 70, 456, 103, ui.YELLOW, 6)
        s.text(366, 72, 24, K, 1, '▲ 大风黄色预警')
        s.text(456, 114, 17, B, 2, '3小时后小雨')

    s.line(16,464,149,1,K)
    for i,(w,t) in enumerate(zip(['多云','阴','小雨','小雨','阴','多云'],[13,14,13,12,13,14])):
        x = 55 + i*74
        s.text(x,161,17,K,1,f'{10+i}:00')
        s.text(x,186,24,B if w=='小雨' else K,1,w)
        s.text(x,218,17,B,1,f'{t}℃')

    for i,(day,w,t) in enumerate([('明天  01/03','阴','13℃ / 7℃'),('周一  01/04','多云','3℃ / -5℃'),('周二  01/05','晴','-2℃ / -10℃')]):
        y = 251 + 33*i
        s.text(24,y,24,K,0,day)
        s.text(211,y,24,K,1,w)
        s.text(456,y,24,B,2,t)
    s.line(16,464,356,2,K)
    for y,label,value,threshold,detail,values in [
        (367,'电费余额',balances[0],10,'昨日 ¥3.26',[2.7,3.1,2.4,4.2,3.8,2.9,3.26]),
        (526,'饭卡余额',balances[1],30,'今日 ¥4.50',[16,22,13,25,17,12,21.5])]:
        s.text(22,y,24,B,0,label)
        amount = f'¥{value:.2f}'
        if value < threshold:
            right = 22 + fonts[34].width(amount) + 10
            assert right < 218
            s.round_fill(12,y+33,right,y+77,ui.RED,8)
            s.text(22,y+36,34,ui.WHITE,0,amount)
        else:
            s.text(22,y+36,34,G,0,amount)
        s.text(22,y+81,24,K,0,detail)
        trend(s,y+29,values)
    s.line(16,464,515,1,K)

    s.text(22,643,17,K,0,'最近 08:05 ¥4.50')
    s.text(22,484,17,K,0,'更新 09:30')
    s.line(16,464,674,2,K)
    s.round_outline(18,684,97,709,B,2,6)
    s.text(58,686,17,B,1,'下一节课')
    prefix = '01/04 周一 08:00 · '
    name = '高等数学（上）' if mode == 'normal' else '高等数学（上） · 线性代数'
    room = ' · 教一 101'
    font = fonts[17]
    line = ui.fit_text(font, prefix+name+room, 359)
    assert font.width(line) <= 359
    s.text(105,686,17,K,0,line)
    print(line)
    for e in s.elems:
        if e[0]=='text':
            _,x,y,size,_,text=e
            missing = ''.join(c for c in text if ord(c) not in fonts[size].index)
            if missing:
                raise ValueError(missing)
            assert 0<=x and x+fonts[size].width(text)<=480
    img = s.render()
    filename = 'preview_alerts_v17.png' if multiple else 'preview_forecast_v17.png'
    img.save(ui.ROOT/'server'/(output or (filename if mode=='normal' else f'preview_long_{mode}_v17.png')))
    return img


if __name__=='__main__':
    preview()
    preview(True)
    preview(True, 'end')
    preview(True, balances=(5.60, 12.30), output='preview_low_both.png')
    preview(balances=(5.60, 165.70), output='preview_low_electricity.png')
