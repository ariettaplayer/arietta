// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A list for the views: rows of values under role names given once. Small enough to be the one
// model class of the app; the lists it carries (albums, tracks, the queue) are read from the
// library or the session whole, and either replaced whole (reset) or compared with what was
// there (update).
#include <QAbstractListModel>
#include <QHash>
#include <QStringList>
#include <QVariant>
#include <QVector>

class RowModel : public QAbstractListModel {
	Q_OBJECT
	Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
	explicit RowModel(const QStringList& roles, QObject* parent = nullptr) : QAbstractListModel(parent), roles_(roles) {}

	int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : (int)rows_.size(); }
	QVariant data(const QModelIndex& index, int role) const override {
		const int column = role - Qt::UserRole;
		if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size() || column < 0 || column >= rows_[index.row()].size()) return {};
		return rows_[index.row()][column];
	}
	QHash<int, QByteArray> roleNames() const override {
		QHash<int, QByteArray> names;
		for (int i = 0; i < roles_.size(); ++i) names[Qt::UserRole + i] = roles_[i].toUtf8();
		return names;
	}
	int count() const { return (int)rows_.size(); }

	void reset(QVector<QVariantList> rows) {
		beginResetModel();
		rows_ = std::move(rows);
		endResetModel();
		emit countChanged();
	}
	// The rows anew, telling the views only what differs, so that a list stays where it is while
	// the library changes underneath it. Rows are told apart by their first value (an id). Where
	// that does not work out (ids twice, rows in another order, very many changes), it is a reset.
	void update(QVector<QVariantList> rows) {
		if (rows_.isEmpty() || rows.isEmpty()) {
			if (!rows_.isEmpty() || !rows.isEmpty()) reset(std::move(rows));
			return;
		}
		const auto id = [](const QVariantList& row) { return row.isEmpty() ? QString() : row[0].toString(); };
		QHash<QString, int> old_place, new_place;
		for (int i = 0; i < rows_.size(); ++i) old_place.insert(id(rows_[i]), i);
		for (int i = 0; i < rows.size(); ++i) new_place.insert(id(rows[i]), i);
		if (old_place.size() != rows_.size() || new_place.size() != rows.size()) return reset(std::move(rows));
		// The rows that stay must come in the order they had.
		int before = -1, runs = 0;
		bool in_run = false;
		for (int i = 0; i < rows.size(); ++i) {
			const auto was = old_place.constFind(id(rows[i]));
			if (was == old_place.constEnd()) {
				runs += !in_run;
				in_run = true;
				continue;
			}
			in_run = false;
			if (*was < before) return reset(std::move(rows));
			before = *was;
		}
		in_run = false;
		for (int i = 0; i < rows_.size(); ++i) {
			const bool goes = !new_place.contains(id(rows_[i]));
			runs += goes && !in_run;
			in_run = goes;
		}
		if (runs > 40) return reset(std::move(rows));
		const int count_before = (int)rows_.size();
		// Out with what is gone, from the end, so that the places of the rest still hold.
		for (int i = (int)rows_.size() - 1; i >= 0; --i) {
			if (new_place.contains(id(rows_[i]))) continue;
			int first = i;
			while (first > 0 && !new_place.contains(id(rows_[first - 1]))) --first;
			beginRemoveRows({}, first, i);
			rows_.remove(first, i - first + 1);
			endRemoveRows();
			i = first;
		}
		// In with what is new, from the front: everything before it is in its final place by then.
		for (int i = 0; i < rows.size(); ++i) {
			if (old_place.contains(id(rows[i]))) continue;
			int last = i;
			while (last + 1 < rows.size() && !old_place.contains(id(rows[last + 1]))) ++last;
			beginInsertRows({}, i, last);
			for (int k = i; k <= last; ++k) rows_.insert(k, rows[k]);
			endInsertRows();
			i = last;
		}
		for (int i = 0; i < rows.size(); ++i) {
			if (rows_[i] == rows[i]) continue;
			rows_[i] = rows[i];
			emit dataChanged(index(i), index(i));
		}
		if ((int)rows_.size() != count_before) emit countChanged();
	}
	// One value of one row, without telling the views that everything is new.
	void set(int row, const QString& role, const QVariant& value) {
		const int column = (int)roles_.indexOf(role);
		if (row < 0 || row >= rows_.size() || column < 0 || rows_[row][column] == value) return;
		rows_[row][column] = value;
		emit dataChanged(index(row), index(row), {Qt::UserRole + column});
	}
	Q_INVOKABLE QVariant value(int row, const QString& role) const {
		const int column = (int)roles_.indexOf(role);
		return row >= 0 && row < rows_.size() && column >= 0 ? rows_[row][column] : QVariant();
	}

	// Every row's value of one role, in order: what a list chooses many of (all of it, a stretch)
	// in one call, which a list of a hundred thousand rows asks for at once.
	Q_INVOKABLE QVariantList values(const QString& role) const {
		QVariantList out;
		const int column = (int)roles_.indexOf(role);
		if (column < 0) return out;
		out.reserve(rows_.size());
		for (const QVariantList& row : rows_) out.push_back(column < row.size() ? row[column] : QVariant());
		return out;
	}

signals:
	void countChanged();

private:
	QStringList roles_;
	QVector<QVariantList> rows_;
};
