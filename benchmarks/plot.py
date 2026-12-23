from pathlib import Path
import json
import sys
from statistics import median
import matplotlib.pyplot as plt

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("results/latest")
system = json.loads((root / "environment.json").read_text())["system"]
data = json.loads((root/'runs.json').read_text())
counts = [1, 10, 50, 100, 500, 1000]


def metric(key, n, workers, mode='off', load='get'):
    return median(r[key] for r in data if (r['clients'], r['workers'], r['aof'], r['workload'])
                  == (n, workers, mode, load))


fig, axes = plt.subplots(1, 3, figsize=(13, 4.6), layout='constrained')
fig.suptitle(f'RedisLite   /   {system} loopback   •   median of three runs', weight='bold', fontsize=16)
for ax in axes:
    ax.spines[['right','top','left']].set_visible(False)
    ax.grid(axis='y', color='#dce4eb')
    ax.set_axisbelow(True)
for ax, key, title in zip(axes, ['ops_s','p99_us'], ['GET  ·  thousand ops/s','GET  ·  P99 (ms, log scale)']):
    ax.set_title(title,pad=16)
    for workers, color in [(1,'#4755be'),(4,'#008677')]:
        ax.plot(list(map(str,counts)), [metric(key,n,workers)/1000 for n in counts],
                marker='o',linewidth=2.3,color=color,label=f'{workers} worker'+('s' if workers>1 else ''))
    ax.set_xlabel('Concurrent clients')
    ax.legend(frameon=False)
axes[0].set_ylim(bottom=0)
axes[1].set_yscale('log')
modes=['off','buffered','periodic','durable']
bars=axes[2].bar(modes,[metric('ops_s',10,4,m,'set') for m in modes],color=['#4755be','#008677','#008677','#c45629'])
axes[2].set_title('SET  ·  ops/s at 10 clients, 4 workers',pad=16)
axes[2].bar_label(bars,fmt='%.0f',padding=4)
axes[2].set_ylim(0,max(b.get_height() for b in bars)*1.15)
fig.savefig(root/'performance.png',dpi=170)
