insert into import_version (version) select v.id from version v join changeset c on c.id = v.changeset
  where c.action = 'bulkLoad' and not exists (select 1 from import_version i where i.version = v.id)
  and not exists (select 1 from quad_hist h where h.added_in = v.id and h.retired_in = v.id);
delete from edit e using import_version i where e.version = i.version;
