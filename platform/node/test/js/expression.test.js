'use strict';

var test = require('tape');
var mbgl = require('../../index');

function feature(properties) {
    return {
        type: 'Feature',
        properties: properties || {},
        geometry: {type: 'Point', coordinates: [0, 0]}
    };
}

test('Expression', function(t) {
    t.test('parse requires an expression', function(t) {
        t.throws(function() {
            mbgl.Expression.parse();
        }, /Requires a JSON style expression argument/);
        t.end();
    });

    t.test('parse returns errors for an unknown operator', function(t) {
        var errors = mbgl.Expression.parse(['not-an-operator', 1]);
        t.ok(Array.isArray(errors), 'returns an array of errors');
        t.ok(errors.length > 0, 'reports at least one error');
        t.equal(typeof errors[0].key, 'string', 'error has a key');
        t.equal(typeof errors[0].error, 'string', 'error has a message');
        t.end();
    });

    t.test('evaluates a feature property', function(t) {
        var expression = mbgl.Expression.parse(['get', 'name']);
        t.ok(expression instanceof mbgl.Expression);
        t.equal(expression.isFeatureConstant(), false);
        t.equal(expression.isZoomConstant(), true);
        t.equal(expression.evaluate({}, feature({name: 'Bangkok'})), 'Bangkok');
        t.equal(expression.evaluate({}, feature({})), null, 'missing property evaluates to null');
        t.end();
    });

    t.test('evaluates arithmetic on properties', function(t) {
        var expression = mbgl.Expression.parse(['*', ['get', 'population'], 2], {kind: 'number'});
        t.equal(expression.getType(), 'number');
        t.equal(expression.evaluate({}, feature({population: 21})), 42);
        t.end();
    });

    t.test('interpolates over zoom', function(t) {
        var expression = mbgl.Expression.parse(['interpolate', ['linear'], ['zoom'], 0, 0, 10, 100], {kind: 'number'});
        t.equal(expression.getType(), 'number');
        t.equal(expression.isZoomConstant(), false);
        t.equal(expression.isFeatureConstant(), true);
        t.equal(expression.evaluate({zoom: 5}, feature()), 50);
        t.equal(expression.evaluate({zoom: 20}, feature()), 100, 'clamps above the last stop');
        t.end();
    });

    t.test('converts a legacy zoom function', function(t) {
        var expression = mbgl.Expression.parse({stops: [[0, 0], [10, 100]]}, {kind: 'number'});
        t.ok(expression instanceof mbgl.Expression);
        t.equal(expression.isZoomConstant(), false);
        t.equal(expression.evaluate({zoom: 5}, feature()), 50);
        t.end();
    });

    t.test('returns colors as [r, g, b, a]', function(t) {
        var expression = mbgl.Expression.parse(['to-color', ['get', 'color']], {kind: 'color'});
        t.equal(expression.getType(), 'color');
        t.deepEqual(expression.evaluate({}, feature({color: '#ff0000'})), [1, 0, 0, 1]);
        t.end();
    });

    t.test('returns an error object when evaluation fails', function(t) {
        var expression = mbgl.Expression.parse(['number', ['get', 'value']]);
        var result = expression.evaluate({}, feature({value: 'not a number'}));
        t.equal(typeof result.error, 'string', 'result carries the error message');
        t.end();
    });

    t.test('evaluate requires globals and a feature', function(t) {
        var expression = mbgl.Expression.parse(['get', 'name']);
        t.throws(function() {
            expression.evaluate();
        }, /Requires globals and feature arguments/);
        t.end();
    });

    t.test('round-trips through serialize', function(t) {
        var input = ['case', ['>', ['get', 'population'], 1000], 'city', 'town'];
        var expression = mbgl.Expression.parse(input, {kind: 'string'});
        var serialized = expression.serialize();
        t.ok(Array.isArray(serialized), 'serializes to an array');

        var reparsed = mbgl.Expression.parse(serialized, {kind: 'string'});
        t.ok(reparsed instanceof mbgl.Expression, 'serialized form parses again');
        [500, 5000].forEach(function(population) {
            var f = feature({population: population});
            t.equal(reparsed.evaluate({}, f), expression.evaluate({}, f), 'same result for population ' + population);
        });
        t.equal(expression.evaluate({}, feature({population: 5000})), 'city');
        t.end();
    });

    t.end();
});
