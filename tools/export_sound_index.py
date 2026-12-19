'''Export searchable metadata from the local sound analysis indexes.'''

import argparse
import csv
import pickle
from pathlib import Path


class DataOnlyUnpickler(pickle.Unpickler):
    def find_class(self, module, name):
        raise pickle.UnpicklingError(f"Object loading is disabled ({module}.{name})")


def write_table(directory, filename, columns, rows):
    with (directory / filename).open("w", encoding="utf-8", newline="") as output:
        writer = csv.writer(output, delimiter=chr(9), lineterminator=chr(10))
        writer.writerow(columns)
        writer.writerows(rows)


def condition_text(conditions, groups):
    labels = []
    for group_id, value_id in conditions:
        group = groups.get(group_id, {})
        name = group.get("name", str(group_id))
        value = group.get("values", {}).get(value_id, str(value_id))
        labels.append(f"{name}={value} [{group_id}:{value_id}]")
    return "; ".join(labels)


def export_retold(directory, model):
    events = sorted(model["events"].items(), key=lambda item: (item[1]["name"].casefold(), item[0]))
    groups = model["switch_groups"] | model["state_groups"]
    write_table(
        directory,
        "RetoldSoundEvents.tsv",
        ("Event ID", "Event name", "Authoring bank", "Playback type", "Branches resolved"),
        ((event_id, event["name"], event["bank"], event["type"], len(event["leaves"]))
         for event_id, event in events),
    )
    write_table(
        directory,
        "RetoldSoundVariants.tsv",
        ("Event ID", "Branch number", "Conditions", "Wwise media IDs"),
        ((event_id, number, condition_text(branch["conds"], groups),
          ", ".join(map(str, branch["media"])))
         for event_id, event in events for number, branch in enumerate(event["leaves"], 1)),
    )
    write_table(
        directory,
        "RetoldSoundFiles.tsv",
        ("Wwise media ID", "Source name"),
        ((media_id, fields["short"].replace("\\", "/"))
         for media_id, fields in sorted(model["media"].items())),
    )


def export_legends(directory, index):
    with index.open(encoding="utf-8", newline="") as source:
        rows = [(path, {"P": "persistentLoading_PC.ipk", "B": "Bundle_PC.ipk"}[pack], int(size))
                for pack, size, path in csv.reader(source, delimiter="	")]
    write_table(directory, "ClassicLegendsSoundFiles.tsv", ("Virtual path", "PC archive", "Stored bytes"),
                sorted(set(rows), key=lambda row: (row[0].casefold(), row[1])))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("retold_model", type=Path, help="Local work/map/events_model.pkl")
    parser.add_argument("legends_index", type=Path, help="Local work/ipk2013_wavs.tsv")
    parser.add_argument("output_directory", type=Path)
    args = parser.parse_args()
    args.output_directory.mkdir(parents=True, exist_ok=True)
    with args.retold_model.open("rb") as source:
        export_retold(args.output_directory, DataOnlyUnpickler(source).load())
    export_legends(args.output_directory, args.legends_index)


if __name__ == "__main__":
    main()
