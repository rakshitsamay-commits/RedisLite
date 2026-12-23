"""Tk dashboard reading one real INFO response per second."""
import tkinter as tk
import sys
import queue
import threading
import time
from collections import deque
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tests'))
from system_test import Client

updates = queue.SimpleQueue()


def monitor(port):
    while True:
        c = None
        try:
            c = Client(port)
            previous = c.info()
            while True:
                time.sleep(1)
                now = c.info()
                elapsed = float(now['uptime_seconds'])-float(previous['uptime_seconds'])
                rate = (int(now['commands'])-int(previous['commands']))/elapsed
                previous = now
                updates.put([rate, int(now['estimated_bytes'])/1048576, int(now['clients']),
                             int(now['keys']), 100*float(now['hit_ratio']), int(now['evictions']),
                             int(now['expired']), float(now['avg_us'])])
        except (OSError, EOFError, ValueError, ZeroDivisionError):
            updates.put(None)
            time.sleep(2)
        finally:
            if c:
                c.close()


def refresh():
    while not updates.empty():
        values = updates.get()
        status.config(text='LIVE  /  1s' if values else 'Disconnected · retrying')
        for i,(plot,history) in enumerate(cards):
            plot.delete('all')
            if not values:
                history.clear()
                continue
            history.append(values[i])
            plot.create_text(16,20,anchor='w',text=f'{values[i]:,.2f}' if i in (0,1,4,7) else f'{values[i]:,}',
                             fill='white',font=('Consolas',19,'bold'))
            points = [(16+j*(plot.winfo_width()-32)/59,97-v*48/max(max(history),.001))
                      for j,v in enumerate(history)]
            if len(points)>1:
                plot.create_line(*points,fill='#50e2bc',width=2)
    root.after(200,refresh)


if __name__ == '__main__':
    root=tk.Tk()
    root.title('RedisLite • Local monitor')
    root.configure(bg='#0b1120')
    root.minsize(700,700)
    tk.Label(root,text='RedisLite    /    Overview',bg='#0b1120',fg='white',font=('Segoe UI',18,'bold')).grid(row=0,column=0,pady=14)
    status=tk.Label(root,text='Connecting',bg='#0b1120',fg='#50e2bc')
    status.grid(row=0,column=1)
    cards=[]
    for i,title in enumerate(['Commands / s','Estimated MiB','Clients','Keys','Hit ratio %','Evictions','Expirations','Mean latency · µs since start']):
        root.columnconfigure(i%2,weight=1)
        box=tk.Frame(root,bg='#172238')
        box.grid(row=i//2+1,column=i%2,padx=8,pady=6,sticky='ew')
        tk.Label(box,text=title,bg='#172238',fg='#afc3e0',font=('Segoe UI',11)).pack(anchor='w',padx=14,pady=3)
        plot=tk.Canvas(box,bg='#172238',height=104,width=310,highlightthickness=0)
        plot.pack(fill='x')
        cards.append((plot,deque(maxlen=60)))
    threading.Thread(target=monitor,args=(int(sys.argv[1]) if len(sys.argv)>1 else 6380,),daemon=True).start()
    refresh()
    root.mainloop()
