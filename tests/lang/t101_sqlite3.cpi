import sqlite3
db = sqlite3.connect(':memory:')
db.execute('create table t (id integer primary key, name text, score real, data blob)')
db.execute('insert into t (name, score, data) values (?, ?, ?)', ('an', 1.5, b'\x00\x01\xff'))
db.executemany('insert into t (name, score) values (?, ?)', [('bình', 2.0), ('chi', 3.25), ('dũng', None)])
db.commit()
cur = db.execute('select id, name, score from t order by id')
print([d[0] for d in cur.description])
print(cur.fetchone())
print(cur.fetchmany(2))
print(cur.fetchall())
print(db.execute('select data from t where id = 1').fetchone())
print(db.execute('select count(*), sum(score) from t').fetchone())
c = db.execute("insert into t (name) values (:n)", {'n': 'e'})
print(c.rowcount, c.lastrowid)
db.rollback()
print(db.execute('select count(*) from t').fetchone()[0])
try:
    db.execute('insert into t (id, name) values (1, "dup")')
except sqlite3.IntegrityError as e:
    print('IntegrityError', e)
try:
    db.execute('select * from nope')
except sqlite3.OperationalError as e:
    print('OperationalError', e)
db.row_factory = sqlite3.Row
r = db.execute('select id, name from t where id = 2').fetchone()
print(r['name'], r[0], r.keys())
db.row_factory = None
db.executescript('create table u (a); insert into u values (1); insert into u values (2);')
print(db.execute('select a from u').fetchall())
for row in db.execute('select a from u where a > ?', (1,)):
    print(row)
with db:
    db.execute('insert into u values (3)')
print(db.execute('select max(a) from u').fetchone())
try:
    db.execute('select ?', (1, 2))
except sqlite3.ProgrammingError as e:
    print('ProgrammingError')
db.close()
try:
    db.execute('select 1')
except sqlite3.ProgrammingError as e:
    print(e)
print(sqlite3.sqlite_version.count('.') == 2)
