import random, sys
random.seed(int(sys.argv[1])); n = int(sys.argv[2])
words = open('/usr/share/dict/words').read().split() if __import__('os').path.exists('/usr/share/dict/words') else []
base = "the a of and to in is it you that he was for on are with as I his they be at one have this from or had by hot word but what some we can out other were all there when up use your how said an each she which do their time if will way about many then them write would like so these her long make thing see him two has look more day could go come did number sound no most people my over know water than call first who may down side been now find any new work part take get place made live where after back little only round man year came show every good me give our under name very through just form sentence great think say help low line differ turn cause much mean before move right boy old too same tell does set three want air well also play small end put home read hand port large spell add even land here must big high such follow act why ask men change went light kind off need house picture try us again animal point mother world near build self earth father".split()
words += ["Dr","St","Mt","Jan","Feb","Mar","Apr","Jun","Jul","Aug","Sept","Oct","Nov","Dec","IBM","NASA","CamelCase","McDonald","O'Brien","isn't","cats'","rock'n'roll","x","q","zz","rhythm","psychology","knight","through","though","phone","quiche","yacht","colonel","Wednesday","Mississippi"]
punct = list('!"#$%&\'()*+,-./:;<=>?@[\\]^_`{|}~')
def num():
    r = random.random()
    if r < .2: return str(random.randint(0, 100))
    if r < .35: return str(random.randint(0, 10**random.randint(1, 13)))
    if r < .45: return '{:,}'.format(random.randint(1000, 10**9))
    if r < .55: return '$' + str(random.randint(0, 9999)) + random.choice(['', '.99', '.5', '.123', '.00', '.05'])
    if r < .65: return '%d/%d/%d' % (random.randint(0, 14), random.randint(0, 33), random.choice([93, 1993, 2000, 5, 0, 12345]))
    if r < .75: return str(random.randint(1, 40)) + random.choice(['st', 'nd', 'rd', 'th', 'ND', 'Th'])
    if r < .85: return random.choice(['-', '+', '.', '']) + str(random.randint(0, 999)) + random.choice(['', '.', '.5', '%'])
    return ''.join(random.choice('0123456789-/.,') for _ in range(random.randint(1, 12)))
def rword():
    w = ''.join(random.choice('abcdefghijklmnopqrstuvwxyz\'') for _ in range(random.randint(1, 14)))
    return w
for _ in range(n):
    toks = []
    for _ in range(random.randint(1, 14)):
        r = random.random()
        if r < .45 and words: t = random.choice(words)
        elif r < .6: t = rword()
        elif r < .75: t = num()
        elif r < .9: t = random.choice(punct) * random.choice([1, 1, 1, 2, 3])
        elif r < .93: t = '<<' + random.choice('MFBTSVPmx7~') + str(random.randint(0, 9))
        elif r < .95: t = '>>'
        else: t = random.choice(['\t', '\x01', '\xe9t\xe9', '\x7f', '\xff', '  '])
        c = random.random()
        if c < .2: t = t.upper()
        elif c < .4: t = t.capitalize()
        toks.append(t)
    sep = random.choice([' ', ' ', ' ', ''])
    s = sep.join(toks) + random.choice(['.', '!', '?', '', ',', ';', '...', '."', ')'])
    print(s.replace('\n', ' '))
